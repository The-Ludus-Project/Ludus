#include "internal/render_graph_preview.h"
#include "internal/cpu_graph_session.h"
#include "internal/gpu_fault_message.h"
#include "internal/graph_buffer_reader.h"
#include "internal/graph_pixel_reader.h"
#include "internal/graph_preview_size.h"
#include "internal/light_transformer_preview_setup.h"
#include "internal/preview_lighting.h"
#include "internal/texture_comparison.h"

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "renderer_light_transformer_encoder.h"
#endif
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/ray.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/runtime/resources/scene.h>

#include "internal/offscreen_frame_reader.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_resources.h"
#include "internal/render_graph_world_members.h"
#include "internal/render_target_reader.h"
#include "internal/world_data_render_feed.h"
#include "internal/world_terrain.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QScopedPointer>
#include <QSize>
#include <QStringList>

#include <new>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
/// Wall-clock producer deadline, independent of the completion polling cadence.
constexpr int32 MAX_PRODUCER_MILLISECONDS = 10'000;
/// First-use software shader execution can exceed an ordinary frame's deadline.
constexpr int32 FIRST_SAMPLE_PRODUCER_MILLISECONDS = 120'000;
/// Interval between failure summary read-backs; each reads 256 bytes of one ray pass.
constexpr int64 FAILURE_POLL_MILLISECONDS = 500;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000.0;
} // namespace

QString DescribeRasterStatus(rhi::RasterStatus status)
{
    switch (status)
    {
        case rhi::RasterStatus::Ready:
            return QStringLiteral("Ready");
        case rhi::RasterStatus::Pending:
            return QStringLiteral("Pending");
        case rhi::RasterStatus::NotReady:
            return QStringLiteral("NotReady");
        case rhi::RasterStatus::Failed:
            return QStringLiteral("Failed");
        case rhi::RasterStatus::InvalidHandle:
            return QStringLiteral("InvalidHandle");
        case rhi::RasterStatus::InvalidState:
            return QStringLiteral("InvalidState");
        case rhi::RasterStatus::InvalidDescription:
            return QStringLiteral("InvalidDescription");
        case rhi::RasterStatus::Unsupported:
            return QStringLiteral("Unsupported");
        case rhi::RasterStatus::CapacityExceeded:
            return QStringLiteral("CapacityExceeded");
        case rhi::RasterStatus::IdentityExhausted:
            return QStringLiteral("IdentityExhausted");
        case rhi::RasterStatus::OutOfMemory:
            return QStringLiteral("OutOfMemory");
        case rhi::RasterStatus::DeviceLost:
            return QStringLiteral("DeviceLost");
    }
    return QStringLiteral("Unknown");
}

namespace
{
QString DescribePackageStatus(renderer::RenderGraphPackageStatus status)
{
    switch (status)
    {
        case renderer::RenderGraphPackageStatus::Ready:
            return QStringLiteral("Ready");
        case renderer::RenderGraphPackageStatus::Malformed:
            return QStringLiteral("Malformed");
        case renderer::RenderGraphPackageStatus::UnsupportedVersion:
            return QStringLiteral("UnsupportedVersion");
        case renderer::RenderGraphPackageStatus::CapacityExceeded:
            return QStringLiteral("CapacityExceeded");
        case renderer::RenderGraphPackageStatus::OutOfMemory:
            return QStringLiteral("OutOfMemory");
        case renderer::RenderGraphPackageStatus::InvalidState:
            return QStringLiteral("InvalidState");
    }
    return QStringLiteral("Unknown");
}

bool IsAccepted(rhi::RasterStatus status)
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}

/// The refused member's entity name, or its identity when the World no longer has it.
QString NameRejectedSource(const renderer::SceneShaderDiagnostics& diagnostics, const QString& sourceName)
{
    constexpr int32 HEXADECIMAL = 16;
    return sourceName.isEmpty() == false
               ? QStringLiteral("'%1'").arg(sourceName)
               : QStringLiteral("source %1").arg(diagnostics.ErrorSourceId, HEXADECIMAL, HEXADECIMAL, QLatin1Char('0'));
}
/// Name the distance field a graph refused, the query roles or property at fault, and the repair. Empty for None.
QString DescribeFieldFailure(const renderer::SceneShaderDiagnostics& diagnostics, const QString& sourceName)
{
    const QString name = NameRejectedSource(diagnostics, sourceName);
    switch (diagnostics.FieldError)
    {
        case renderer::BoundedFieldError::None:
            return {};
        case renderer::BoundedFieldError::MissingProvider:
            return QStringLiteral("The graph's closest-hit and visibility queries cannot march the distance field %1, "
                                  "so its rays would pass through it. Choose Mixed geometry, add \"Field\" to "
                                  "scene_interface.scene_query_providers in the graph's shader manifest and build "
                                  "again, or turn off Enabled on %1.")
                .arg(name);
        case renderer::BoundedFieldError::Capacity:
            return QStringLiteral("The World has more than %1 distance fields. Disable or remove some of them.")
                .arg(renderer::MAX_BOUNDED_FIELDS);
        case renderer::BoundedFieldError::Shape:
            return QStringLiteral("The distance field %1 has no usable shape. Give it a half size or Rounding above "
                                  "0, nonzero scales and Maximum steps from 1 to %2.")
                .arg(name)
                .arg(renderer::MAX_BOUNDED_FIELD_STEPS);
        case renderer::BoundedFieldError::MissingMaterial:
        case renderer::BoundedFieldError::UnsupportedMaterial:
            return QStringLiteral("The distance field %1 needs an opaque material with constant values and no "
                                  "emission. Set its colour, Metallic and Roughness.")
                .arg(name);
    }
    return {};
}
/// Name the analytic surface a graph refused, the query roles or property at fault, and the repair. Empty for None.
QString DescribeAnalyticSurfaceFailure(const renderer::SceneShaderDiagnostics& diagnostics, const QString& sourceName)
{
    const QString name = NameRejectedSource(diagnostics, sourceName);
    switch (diagnostics.AnalyticError)
    {
        case renderer::AnalyticSurfaceError::None:
            return {};
        case renderer::AnalyticSurfaceError::MissingProvider:
            return QStringLiteral("The graph's closest-hit and visibility queries cannot intersect the analytic "
                                  "surface %1, so its rays would pass through it. Add \"Analytic\" to "
                                  "scene_interface.scene_query_providers in the graph's shader manifest and build "
                                  "again, or turn off Enabled on %1.")
                .arg(name);
        case renderer::AnalyticSurfaceError::StaleProvider:
            return QStringLiteral("The graph was built before half-planes or planar masks, so its rays would meet "
                                  "another shape at %1. Build the graph again, or turn off Enabled on %1.")
                .arg(name);
        case renderer::AnalyticSurfaceError::Capacity:
            return QStringLiteral("The World has more than %1 analytic surfaces. Disable or remove some of them.")
                .arg(renderer::MAX_ANALYTIC_SURFACES);
        case renderer::AnalyticSurfaceError::Mask:
            return QStringLiteral("Opening %1 of the planar mask %2 is invalid. %3")
                .arg(QString::number(diagnostics.ErrorOpening + 1),
                     name,
                     QString::fromUtf8(renderer::DescribePlanarMaskError(diagnostics.MaskError)));
        case renderer::AnalyticSurfaceError::Shape:
            return QStringLiteral("The analytic surface %1 has a Transform that cannot be inverted. Set nonzero "
                                  "scales and finite values.")
                .arg(name);
        case renderer::AnalyticSurfaceError::MissingMaterial:
        case renderer::AnalyticSurfaceError::UnsupportedMaterial:
            return QStringLiteral("The analytic surface %1 needs an opaque material with constant values and no "
                                  "emission. Set its colour, Metallic and Roughness.")
                .arg(name);
    }
    return {};
}
} // namespace

QString DescribeRenderGraphExtractionFailure(rhi::RasterStatus status,
                                             const renderer::SceneShaderDiagnostics& diagnostics,
                                             foundation::BorrowedView<const renderer::SceneShaderMaterial> materials,
                                             const QString& sourceName)
{
    if (diagnostics.AnalyticError != renderer::AnalyticSurfaceError::None)
    {
        return DescribeAnalyticSurfaceFailure(diagnostics, sourceName) + QStringLiteral(" The shown frame is kept.");
    }
    if (diagnostics.FieldError != renderer::BoundedFieldError::None)
    {
        return DescribeFieldFailure(diagnostics, sourceName) + QStringLiteral(" The shown frame is kept.");
    }
    if (diagnostics.DetectorError != renderer::VirtualDetectorError::None)
    {
        return QStringLiteral("Virtual Detector: %1 The shown frame is kept.")
            .arg(QString::fromUtf8(renderer::DescribeVirtualDetectorError(diagnostics.DetectorError)));
    }
    if (status == rhi::RasterStatus::Unsupported && diagnostics.ErrorMaterial < materials.GetSize() &&
        materials[diagnostics.ErrorMaterial].CliffRepeatMetres > 0)
    {
        return QStringLiteral("Cliff projection requires Raster. Switch to Raster or set Cliff repeat to zero "
                              "on the World material. The shown frame is kept.");
    }
    if (status == rhi::RasterStatus::Unsupported && diagnostics.ErrorMaterial < materials.GetSize() &&
        materials[diagnostics.ErrorMaterial].TerrainControl.Bytes != nullptr)
    {
        return QStringLiteral("Layered terrain requires Raster. Switch to Raster, or turn off Layered materials on "
                              "the Terrain to draw its baked surface. The shown frame is kept.");
    }
    QString budget;
    switch (diagnostics.ExceededBudget)
    {
        case renderer::SceneMemoryBudget::None:
            break;
        case renderer::SceneMemoryBudget::CpuScene:
            budget = QStringLiteral("ray-tracing CPU scene preparation");
            break;
        case renderer::SceneMemoryBudget::CpuScratch:
            budget = QStringLiteral("ray-tracing CPU scratch/upload");
            break;
        case renderer::SceneMemoryBudget::GpuPreview:
            budget = QStringLiteral("ray-tracing GPU preview (including retained frames)");
            break;
        case renderer::SceneMemoryBudget::RhiResources:
            budget = QStringLiteral("device-wide RHI resource");
            break;
        case renderer::SceneMemoryBudget::DeviceStorageRange:
            budget = QStringLiteral("device storage-buffer binding");
            break;
    }
    const QString detail = budget.isEmpty() == true
                               ? QString{}
                               : QStringLiteral(" %1 memory budget exceeded: requires %2 bytes; %3 bytes available.")
                                     .arg(budget)
                                     .arg(diagnostics.RequiredBytes)
                                     .arg(diagnostics.AvailableBytes);
    return QStringLiteral("The World extraction was rejected (%1).%2 The shown frame is kept.")
        .arg(DescribeRasterStatus(status), detail);
}

QString DescribeRenderGraphSceneRejection(renderer::RenderGraphSceneRejection rejection,
                                          const renderer::RenderGraphReport& report,
                                          const QString& sourceName)
{
    switch (rejection)
    {
        case renderer::RenderGraphSceneRejection::None:
            return {};
        case renderer::RenderGraphSceneRejection::CameraDepth:
            return QStringLiteral("The view camera has an infinite far plane or an unknown depth convention, which "
                                  "render graphs cannot draw. Give the camera a finite far plane.");
        case renderer::RenderGraphSceneRejection::Coverage: {
            QStringList causes;
            if (report.Conflicting != 0)
            {
                causes.append(QStringLiteral("%1 item views conflict: remove duplicate items or allow repeated "
                                             "coverage on the passes that draw them")
                                  .arg(report.Conflicting));
            }
            if (report.UnsupportedTransparent != 0)
            {
                causes.append(
                    QStringLiteral("Unsupported Transparent color route for %1 item views (first object %2, "
                                   "camera %3). To keep lit shading, set object and surface tint alpha to 1. "
                                   "For unlit blending, use a flat RendererStatic raster graph. Add a Graphics "
                                   "Pipeline with Transparent / Back to front and connect the opaque pass's "
                                   "color and depth outputs to it")
                        .arg(report.UnsupportedTransparent)
                        .arg(sourceName.isEmpty() == true ? QString::number(report.TransparentSourceId) : sourceName)
                        .arg(report.TransparentCamera));
            }
            else if (report.Unsupported != 0)
            {
                causes.append(QStringLiteral("%1 item views have no compatible pass: add a pass for their material "
                                             "or exclude them")
                                  .arg(report.Unsupported));
            }
            return causes.isEmpty() == true ? QStringLiteral("The graph configuration does not cover every World item.")
                                            : QStringLiteral("The graph configuration does not cover this World: %1.")
                                                  .arg(causes.join(QStringLiteral("; ")));
        }
        case renderer::RenderGraphSceneRejection::ClearGlassProfile:
            return QStringLiteral("Clear glass needs the Default clustered deferred view on Metal or Vulkan, "
                                  "with Atmosphere and skin diffusion disabled. Turn off Glass refraction (trial) to "
                                  "use the current graph with opaque glass.");
        case renderer::RenderGraphSceneRejection::VisibilityCapacity:
            return QStringLiteral("This view has %1 renderables. RGBA8 visibility supports at most %2. "
                                  "Reduce the renderables in the view or select a non-visibility configuration.")
                .arg(report.VisibilityItemCount)
                .arg(renderer::VISIBILITY_MAX_INSTANCE_COUNT);
        case renderer::RenderGraphSceneRejection::UniformSets: {
            const format::Technique family = format::GetTechniqueFamily(report.UniformSetTechnique);
            const QString technique =
                family == format::Technique::ColorAndDepth         ? QStringLiteral("The opaque color")
                : family == format::Technique::DepthOnly           ? QStringLiteral("The opaque depth-only")
                : family == format::Technique::MaskedColorAndDepth ? QStringLiteral("The masked color")
                : family == format::Technique::MaskedDepthOnly     ? QStringLiteral("The masked depth-only")
                                                                   : QStringLiteral("A raster");
            const QString first =
                sourceName.isEmpty() == false ? sourceName : QStringLiteral("source %1").arg(report.UniformSetSourceId);
            const QString objects = report.UniformSetExcessItems == 1
                                        ? QStringLiteral("Object %1 uses another set.").arg(first)
                                        : QStringLiteral("%1 objects use other sets, starting with %2.")
                                              .arg(report.UniformSetExcessItems)
                                              .arg(first);
            return QStringLiteral("%1 technique can draw at most %2 distinct sets of per-draw values. %3 Give each "
                                  "the same coverage values as another object so that at most %2 sets remain.")
                .arg(technique)
                .arg(format::MAX_UNIFORM_SETS)
                .arg(objects);
        }
        case renderer::RenderGraphSceneRejection::VoxelProvider:
            return QStringLiteral("The graph cannot trace voxel grid %1. Choose Mixed geometry or add Voxel to "
                                  "scene_interface.scene_query_providers and use v2 ray queries.")
                .arg(report.SceneDiagnostics.ErrorSourceId);
        case renderer::RenderGraphSceneRejection::FieldProvider:
            return DescribeFieldFailure(report.SceneDiagnostics, sourceName);
        case renderer::RenderGraphSceneRejection::AnalyticSurfaceProvider:
            return DescribeAnalyticSurfaceFailure(report.SceneDiagnostics, sourceName);
        case renderer::RenderGraphSceneRejection::TerrainLayers:
            return QStringLiteral("The graph's shaders cannot draw layered terrain. Rebuild the graph, use Raster, or "
                                  "turn off Layered materials on the Terrain to draw its baked surface.");
        case renderer::RenderGraphSceneRejection::Foliage:
            return QStringLiteral("The graph cannot draw painted foliage. Use Raster, or remove the layers under Paint "
                                  "Foliage on the Terrain.");
        case renderer::RenderGraphSceneRejection::MaskedDepthPrepass:
            return QStringLiteral("This World has alpha-masked materials, and the graph's opaque depth-only prepass "
                                  "would seal their cut-out holes. Remove the depth-only prepass from the graph "
                                  "configuration, or set those materials' Alpha to Opaque.");
    }
    return {};
}

QString SummarizeUnrenderedWorldFeatures(renderer::WorldFeatureMask features)
{
    QStringList names;
    for (usize index = 0; index < renderer::WORLD_FEATURE_COUNT; ++index)
    {
        const renderer::WorldFeature feature = static_cast<renderer::WorldFeature>(index);
        if ((features & renderer::GetWorldFeatureBit(feature)) != 0)
        {
            const QString name = QString::fromUtf8(renderer::DescribeWorldFeature(feature).Name);
            // Later names continue the sentence: "Atmosphere sky and aerial perspective".
            names.append(names.isEmpty() == true ? name : name.left(1).toLower() + name.mid(1));
        }
    }
    if (names.isEmpty() == true)
    {
        return {};
    }
    const QString last = names.takeLast();
    const QString joined =
        names.isEmpty() == true ? last : QStringLiteral("%1 and %2").arg(names.join(QStringLiteral(", ")), last);
    return QStringLiteral("%1 not rendered by this graph").arg(joined);
}

QString DescribeUnrenderedWorldFeatures(const QString& configuration, renderer::WorldFeatureMask features)
{
    QStringList names;
    QStringList functions;
    QStringList omissions;
    for (usize index = 0; index < renderer::WORLD_FEATURE_COUNT; ++index)
    {
        const renderer::WorldFeature feature = static_cast<renderer::WorldFeature>(index);
        if ((features & renderer::GetWorldFeatureBit(feature)) == 0)
        {
            continue;
        }
        const renderer::WorldFeatureDescription description = renderer::DescribeWorldFeature(feature);
        names.append(QString::fromUtf8(description.Name));
        if (*description.Function != '\0')
        {
            functions.append(QString::fromUtf8(description.Function));
        }
        omissions.append(QString::fromUtf8(description.Omission));
    }
    if (names.isEmpty() == true)
    {
        return {};
    }
    const QString graph = configuration.isEmpty() == true
                              ? QStringLiteral("The drawing graph")
                              : QStringLiteral("Graph configuration “%1”").arg(configuration);
    const bool hasOnlyMissingAurora = features == renderer::GetWorldFeatureBit(renderer::WorldFeature::Aurora);
    const QString rayHelp = functions.isEmpty() == true
                                ? QString{}
                                : QStringLiteral(" Call %1 from a ray callback, as the World features table in "
                                                 "Render Preview shows.")
                                      .arg(functions.join(QStringLiteral(" and ")));
    const bool isMissingRain = (features & renderer::GetWorldFeatureBit(renderer::WorldFeature::Rain)) != 0;
    const bool hasOnlyMissingFoliage = features == renderer::GetWorldFeatureBit(renderer::WorldFeature::Foliage);
    const bool hasOnlyMissingFog = features == renderer::GetWorldFeatureBit(renderer::WorldFeature::Fog);
    const QString disableHelp =
        isMissingRain == true ? QStringLiteral("select a graph that supports these World features")
        : hasOnlyMissingFog == true
            ? QStringLiteral("use a perspective camera with a lit Atmosphere and no voxel cloud")
        : hasOnlyMissingAurora == true  ? QStringLiteral("turn off Northern lights in Atmosphere Properties")
        : hasOnlyMissingFoliage == true ? QStringLiteral("turn off Dynamic GI if it is on")
                                        : QStringLiteral("disable the Atmosphere entity in the World");
    return QStringLiteral("World features not rendered: %1. %2 draws the World without them. %3%4 Turn on Force "
                          "raster in the viewport toolbar to use the engine's default raster graph, or %5.")
        .arg(names.join(QStringLiteral(", ")), graph, omissions.join(QLatin1Char(' ')), rayHelp, disableHelp);
}

QString DescribeRenderGraphFailureStage(renderer::RenderGraphFailureStage stage)
{
    using Stage = renderer::RenderGraphFailureStage;
    switch (stage)
    {
        case Stage::None:
            return {};
        case Stage::CapabilityAdmission:
            return QStringLiteral("while selecting a configuration for this device. Build a compatible raster "
                                  "configuration or reopen the World with a WebGPU device.");
        case Stage::Setup:
            return QStringLiteral("while setting up its passes and shader programs. Build the graph again with Build "
                                  "Graph and fix the errors it reports; Validate checks its nodes and connections.");
        case Stage::Resize:
            return QStringLiteral(
                "while resizing its targets to the viewport. Reduce the connected RenderSize scale or "
                "fixed dimensions, or make the viewport smaller.");
        case Stage::PipelinePreparation:
            return QStringLiteral(
                "while preparing its pipelines on this GPU. Fix the shader errors in the Output panel "
                "and build the graph again, or turn on Force raster to draw the World with the "
                "engine's default raster graph meanwhile.");
        case Stage::ScenePreparation:
            return QStringLiteral("while preparing the World on the GPU. Reopen the World to prepare it again; if this "
                                  "repeats, hide large objects to find the one the GPU cannot prepare.");
        case Stage::ExtractionInputs:
            return QStringLiteral("while admitting the World extraction: its mesh, object or camera counts do not "
                                  "match what the graph admits. Give the graph one active Camera node for the "
                                  "viewport, and hide objects if the World exceeds the runtime's object or mesh "
                                  "limits.");
        case Stage::CameraValues:
            return QStringLiteral("while reading the viewport camera's exposure or lighting view. Reset the viewport "
                                  "exposure and choose Final output in the viewport menu.");
        case Stage::ItemValues:
            return QStringLiteral("while reading the objects' per-draw values, which are missing or not finite. Build "
                                  "the graph again so its uniform table matches the World, and check objects for "
                                  "non-finite transforms or colors.");
        case Stage::SceneResources:
            return QStringLiteral("while uploading the World's materials, textures and per-draw values. Fix or "
                                  "reassign the materials in the Materials tab whose textures did not load.");
        case Stage::Meshes:
            return QStringLiteral("while uploading the World's meshes: a mesh has invalid bounds or geometry. Hide "
                                  "objects in the Entities list to find it, then import or regenerate it.");
        case Stage::WorldTables:
            return QStringLiteral("while resolving the Atmosphere's sky and haze for its ray passes. Check the "
                                  "Atmosphere entity's Sun and Moon and keep the camera above the ground, or disable "
                                  "the Atmosphere entity.");
        case Stage::LightTransformer:
            return QStringLiteral("while preparing its light transformer model for this World. Check the model "
                                  "assigned to the graph and its entries in the Error List.");
        case Stage::RayScene:
            return QStringLiteral("while building the ray-traced scene for its ray passes: a mesh, material or light "
                                  "could not be packed for ray tracing. Hide objects or disable lights to find which "
                                  "one, or turn on Force raster to draw the World with the engine's default raster "
                                  "graph.");
        case Stage::ExternalInputs:
            return QStringLiteral("while binding its external World Data inputs. Build the graph again so its record "
                                  "layouts match the published ones, and publish each input before drawing.");
    }
    return {};
}

QString DescribeEmptyExternalInputs(const renderer::RenderGraph& graph)
{
    QStringList names;
    for (uint32 input = 0; input < graph.GetExternalInputCount(); ++input)
    {
        renderer::RenderGraphExternalInputState declared;
        if (graph.GetExternalInputState(input, declared) == true && declared.IsPlaceholder == true)
        {
            names.append(
                QString::fromUtf8(declared.Name.GetDataOrNull(), static_cast<qsizetype>(declared.Name.GetSize())));
        }
    }
    if (names.isEmpty() == true)
    {
        return {};
    }
    return QStringLiteral("No World Data is published here for %1, so the graph reads 0 active records. Right-click "
                          "the graph canvas and choose World Data to map its records. A game host publishes them with "
                          "RenderGraphActivation::SetExternalInput.")
        .arg(names.join(QStringLiteral(", ")));
}

QString DescribeRenderGraphInterfaceMismatch()
{
    // Activation compares only the host vertex interface digest; the editor admits per-draw uniforms by name.
    // Its compiled identity never changes at run time, so restarting the editor cannot admit the generation.
    return QStringLiteral("its vertex interface differs from the one this editor supplies. Either the graph's "
                          "RendererStatic vertex schema or vertex shader inputs differ from the engine's, or another "
                          "engine version cooked it. Restarting the editor does not change this. Build & Preview "
                          "again to recook it with this editor's tools; if the message remains, restore the "
                          "RendererStatic vertex schema and vertex inputs from a render graph template.");
}

QString DescribeRenderGraphExecution(const renderer::RenderGraphExecutionReport& report)
{
    if (report.Execution == renderer::RenderGraphExecution::Direct)
    {
        return {};
    }
    const QString mode = report.Execution == renderer::RenderGraphExecution::MergedOrderedGraph
                             ? QStringLiteral("Merged ordered graph")
                             : QStringLiteral("Serial ordered graph");
    const auto passName = [&report](uint32 pass) {
        return pass < report.PassNames.GetSize() ? QString::fromUtf8(report.PassNames[pass].GetData())
                                                 : QStringLiteral("pass %1").arg(pass);
    };
    if (report.Result != rhi::RasterStatus::Ready)
    {
        const QString pass =
            report.FailedPass == format::ABSENT ? QString() : QStringLiteral(" at %1").arg(passName(report.FailedPass));
        return QStringLiteral("%1 rejected (%2%3); the shown frame is kept")
            .arg(mode, DescribeRasterStatus(report.Result), pass);
    }
    uint32 cooked = 0;
    while (cooked < report.PhysicalPassOf.GetSize() && report.PhysicalPassOf[cooked] != format::ABSENT)
    {
        ++cooked;
    }
    const QLocale locale;
    QString summary = QStringLiteral("%1: %2 passes, %3 physical · stores %4, loads %5")
                          .arg(mode)
                          .arg(cooked)
                          .arg(report.RasterPasses)
                          .arg(locale.formattedDataSize(static_cast<qint64>(report.PlannedStoreBytes)),
                               locale.formattedDataSize(static_cast<qint64>(report.PlannedLoadBytes)));
    if (report.PlannedSampledBytes != 0)
    {
        summary += QStringLiteral(", sampled %1")
                       .arg(locale.formattedDataSize(static_cast<qint64>(report.PlannedSampledBytes)));
    }
    for (uint32 pass = 0; pass < cooked; ++pass)
    {
        const renderer::RenderGraphPassBoundary boundary = report.Boundaries[pass];
        if (boundary == renderer::RenderGraphPassBoundary::Merged)
        {
            const renderer::RenderGraphPhysicalPass& group = report.PhysicalPasses[report.PhysicalPassOf[pass]];
            summary += QStringLiteral(" · %1 merged into %2").arg(passName(pass), passName(group.FirstPass));
        }
        else if (boundary == renderer::RenderGraphPassBoundary::InterveningRead ||
                 boundary == renderer::RenderGraphPassBoundary::InterveningOperation)
        {
            summary += QStringLiteral(" · %1 stays split: %2 %3 resource %4 version %5")
                           .arg(passName(pass),
                                passName(report.BoundaryOperation[pass]),
                                boundary == renderer::RenderGraphPassBoundary::InterveningRead
                                    ? QStringLiteral("samples")
                                    : QStringLiteral("runs between, after"))
                           .arg(report.BoundaryResource[pass])
                           .arg(report.BoundaryVersion[pass]);
        }
        else if (boundary == renderer::RenderGraphPassBoundary::Incompatible)
        {
            summary += QStringLiteral(" · %1 stays split: incompatible with %2")
                           .arg(passName(pass), passName(report.BoundaryOperation[pass]));
        }
    }
    return summary;
}

QString DescribeRenderGraphActivationFailure(const renderer::RenderGraphActivationReport& report,
                                             const QString& sourceName)
{
    if (report.Candidate == renderer::RenderGraphCandidateState::RestartRequired)
    {
        return QStringLiteral("Renderer generation %1 cannot draw in this editor (%2): %3 The last good scene is "
                              "kept.")
            .arg(report.CandidateGeneration)
            .arg(DescribeRasterStatus(report.LastFailure))
            .arg(DescribeRenderGraphInterfaceMismatch());
    }
    if (report.Candidate != renderer::RenderGraphCandidateState::Failed)
    {
        return {};
    }
    const QString cause =
        DescribeRenderGraphSceneRejection(report.CandidateRejection, report.CandidateReport, sourceName);
    if (cause.isEmpty() == false)
    {
        return QStringLiteral("Renderer generation %1 cannot draw this World. %2 The last good scene is kept.")
            .arg(report.CandidateGeneration)
            .arg(cause);
    }
    const QString stage = DescribeRenderGraphFailureStage(report.CandidateFailureStage);
    if (stage.isEmpty() == false)
    {
        return QStringLiteral("Renderer generation %1 was rejected (%2) %3 The last good scene is kept.")
            .arg(report.CandidateGeneration)
            .arg(DescribeRasterStatus(report.LastFailure))
            .arg(stage);
    }
    return QStringLiteral("Renderer activation failed (%1) for generation %2; the last good scene is kept.")
        .arg(DescribeRasterStatus(report.LastFailure))
        .arg(report.CandidateGeneration);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) — distinct scene/view/revision inputs.
namespace
{
/// One generation's copy of the extraction's items, whose Uniforms views borrow Values.
struct PackedGenerationItems final
{
    QVector<renderer::RenderGraphItem> Items;
    QVector<float32> Values;
    /// Whether the generation draws the World without its cooked foliage.
    bool HasOmittedFoliage = false;
    /// Empty when every drawn item has its values; otherwise names the objects and fields and the repair.
    QString Problem;
    /// What the Add values repair completes; EntityIds is empty when it cannot, as for an unnamed sidecar.
    RenderGraphUniformRepair Repair;
};

/// Objects named in a per-draw values problem before the rest are counted.
constexpr qsizetype MAX_NAMED_UNIFORM_OBJECTS = 3;

/// Copy the extraction's items and fill each drawn item's per-draw values by name from its World object's coverage.
/// Items that lack values keep none, so the generation rejects the extraction at ItemValues and keeps its frame.
void PackGenerationItems(const RenderGraphExtraction& extraction,
                         const RenderGraphTargetCatalogue& catalogue,
                         renderer::WorldFeatureSupport foliageSupport,
                         PackedGenerationItems& outPacked)
{
    PackedGenerationItems packed;
    packed.Items = extraction.Items;
    // Such a graph would reject the whole World. Draw it without its plants and report them as not rendered.
    if (foliageSupport == renderer::WorldFeatureSupport::NotRendered ||
        extraction.View.DiffuseBounce == renderer::ScreenSpaceDiffuse::DynamicProbes)
    {
        packed.HasOmittedFoliage = ExcludeFoliageItems(packed.Items);
    }
    const qsizetype valueCount = static_cast<qsizetype>(catalogue.UniformValueCount);
    QVector<qsizetype> firstValues(packed.Items.size(), -1);
    QStringList objects;
    QStringList fields;
    QStringList entities;
    for (qsizetype i = 0; i < packed.Items.size() && valueCount != 0; ++i)
    {
        if (packed.Items[i].IsIntentionallyExcluded == true || i >= extraction.Scene.Objects.size())
        {
            continue;
        }
        const PreviewObject& object = extraction.Scene.Objects[i];
        QVector<float32> values;
        QStringList missing;
        if (PackRenderGraphUniforms(catalogue, object.Coverage, values, missing) == false)
        {
            objects.append(object.Name.isEmpty() == true ? object.Id : object.Name);
            entities.append(object.Id);
            for (const QString& field : missing)
            {
                if (fields.contains(field) == false)
                {
                    fields.append(field);
                }
            }
            continue;
        }
        firstValues[i] = packed.Values.size();
        packed.Values += values;
    }
    // Publish views only after every append, so they never point into reallocated storage.
    for (qsizetype i = 0; i < packed.Items.size(); ++i)
    {
        packed.Items[i].Uniforms = firstValues[i] < 0
                                       ? BorrowedView<const float32>{}
                                       : BorrowedView<const float32>{packed.Values.constData() + firstValues[i],
                                                                     static_cast<usize>(valueCount)};
    }
    if (objects.isEmpty() == false && catalogue.HasUniformNames == false)
    {
        packed.Problem = QStringLiteral("The render graph reads %1 per-draw values, but its resource names file does "
                                        "not name them, so World objects cannot supply them. Recook the graph.")
                             .arg(valueCount);
    }
    else if (objects.isEmpty() == false)
    {
        const qsizetype unnamed = objects.size() - MAX_NAMED_UNIFORM_OBJECTS;
        QString named = objects.mid(0, MAX_NAMED_UNIFORM_OBJECTS).join(QStringLiteral(", "));
        if (unnamed > 0)
        {
            named += QStringLiteral(" and %1 more").arg(unnamed);
        }
        QStringList examples;
        for (const QString& field : fields)
        {
            examples.append(QStringLiteral("\"%1\": 0").arg(field));
        }
        packed.Problem =
            QStringLiteral("%1 %2 no per-draw values for %3, which the render graph reads. Add them to the "
                           "renderable's coverage, for example \"coverage\": {\"mode\": \"opaque\", \"values\": {%4}}.")
                .arg(named,
                     objects.size() == 1 ? QStringLiteral("has") : QStringLiteral("have"),
                     fields.join(QStringLiteral(", ")),
                     examples.join(QStringLiteral(", ")));
        packed.Repair.EntityIds = entities;
        packed.Repair.EntityNames = objects;
        packed.Repair.FieldNames = fields;
        packed.Repair.Fields = catalogue.UniformFields;
        packed.Repair.Problem = packed.Problem;
    }
    outPacked = Move(packed);
}
/// The preview's inputs of its graph Updates, which a large World's ray scene may retain.
struct GraphInputSources final
{
    const RenderGraphExtraction& Extraction;
    const PackedGenerationItems& ActiveItems;
    const PackedGenerationItems& CandidateItems;
};
/// @brief The inputs of one graph Update that a large World's ray scene copies on the renderer's worker.
///
/// Everything the Update's meshes, items and scene inputs point into belongs to the extraction (whose scene shares
/// its geometry storage) and the packed generation items. Qt's implicitly shared copies keep exactly those buffers
/// alive and unchanged: a later edit of the preview's own extraction detaches from them.
struct RetainedGraphInputs final
{
    RenderGraphExtraction Extraction;
    PackedGenerationItems ActiveItems;
    PackedGenerationItems CandidateItems;
};
/// RenderGraphInputRetention::RetainOrNull for the preview's GraphInputSources, on the GUI thread during Update.
void* RetainGraphInputs(void* contextOrNull) noexcept
{
    const GraphInputSources& sources = *static_cast<const GraphInputSources*>(contextOrNull);
    return new (std::nothrow) RetainedGraphInputs
    {
        .Extraction = sources.Extraction,
        .ActiveItems = sources.ActiveItems,
        .CandidateItems = sources.CandidateItems,
    };
}
/// RenderGraphInputRetention::ReleaseOrNull, on the GUI thread once the ray scene no longer reads the inputs.
void ReleaseGraphInputs(void* tokenOrNull) noexcept
{
    const QScopedPointer<RetainedGraphInputs> inputs{static_cast<RetainedGraphInputs*>(tokenOrNull)};
}
} // namespace

struct RenderGraphPreview::State final
{
    /// Exported color result and camera count of one staged generation.
    struct Target final
    {
        uint64 Serial = 0;
        uint32 Resource = 0;
        uint32 Width = 0;
        uint32 Height = 0;
        uint32 Cameras = 0;
        bool HasRasterExposure = false;
        /// Authored ToneMap multiplier of the pass drawing Resource when HasRasterExposure; zero otherwise.
        float32 RasterToneMappingExposure = 0;
        /// Curve of that ToneMap.
        renderer::ToneCurve RasterToneCurve = renderer::ToneCurve::Reinhard;
        bool HasLightingViews = false;
        bool HasDefaultRasterLighting = false;
        /// Every texture of the generation, for the texture viewer.
        RenderGraphTargetCatalogue Catalogue;
        QString RendererStatus;
        /// The requested graph draws this generation and the engine default raster graph could replace it (Force
        /// raster).
        bool CanUseRasterFallback = false;
        /// Runtime package and generation identity, for ray path capture of this generation.
        QString PackagePath;
        QString OriginName;
        bool IsDiagnostic = false;
        QByteArray GenerationIdentity;
        QByteArray RuntimeIdentity;
        RenderGraphPreviewSource Source;
        StaticArray<format::Resource, format::MAX_RESOURCES> Descriptions{};
        usize ResourceCount = 0;
        LUDUS_INLINE QSize FitReference(QSize drawable) const noexcept
        {
            return FitGraphPreviewSize(drawable, {Descriptions.GetData(), ResourceCount});
        }
        /// FindRenderGraphCaptureProblem of every logical resource, for the reference capture window.
        StaticArray<renderer::RenderGraphCaptureProblem, format::MAX_RESOURCES> CaptureProblems{};
        /// Plan indices of the ray passes, whose failure summaries the viewport explains.
        StaticArray<uint32, format::MAX_RAY_PASSES> RayPasses{};
        usize RayPassCount = 0;
    };
    /// Latest failure summary of each ray pass of the active generation, polled in turn (pollFailures).
    StaticArray<renderer::RenderGraphRayFailures, format::MAX_RAY_PASSES> Failures{};
    usize FailureCursor = 0;
    uint64 FailureGeneration = 0;
    bool IsFailureRequested = false;
    QElapsedTimer FailureTimer;
    StaticArray<uint8, format::IDENTITY_BYTES> Interface{};
    /// Vertex interface admitted for by-name uniform values; see RenderGraphPreview::AdmitNamedUniforms.
    StaticArray<uint8, format::IDENTITY_BYTES> VertexInterface{};
    bool CanAdmitNamedUniforms = false;
    rhi::RasterShaderDescription CompositeVertex{};
    rhi::RasterShaderDescription CompositeFragment{};
    renderer::RenderGraphActivation Activation;
    WorldDataRenderFeed WorldData;
    bool HasFailedWorldData = false;
    RenderTargetReader Reader;
    GraphDisplayFrames Display;
    bool ShouldPresentDirectly = false;
    bool IsWorkLightEnabled = false;
    bool IsClearGlassEnabled = false;
    bool IsScreenSpaceGiEnabled = false;
    bool IsDynamicGiEnabled = false;
    /// Recording mode requested through SetExecution, and whether it still awaits a frame boundary.
    renderer::RenderGraphExecution Execution = renderer::RenderGraphExecution::Direct;
    bool IsExecutionPending = false;
    bool IsCopyingDisplay = false;
    bool HasGpuFrame = false;
    bool HasPendingPreparation = false;
    /// The latest Tick may draw: the output is visible and no capture owns the device.
    bool CanSubmitFrames = false;
    GraphViewportStatistics Statistics;
    /// Submission-to-presentation time of the active generation's frames; see SlowFramesDetected.
    ViewportSlowFrameMonitor SlowFrames;
    /// Started when advance submits a new frame, before the camera update; read when the frame is published.
    QElapsedTimer FrameTimer;
    /// A streak of slow frames completed during this tick; SlowFramesDetected is emitted after it.
    bool HasSlowFrames = false;
    /// Active package whose raster fallback was already suggested; it is not suggested again this session.
    QString SuggestedFallbackPath;
    ViewportFrameTrace Trace;
    QElapsedTimer ReadbackTimer;
    bool HasCompletedStatisticsFrame = false;
    QString OutputName;
    uint64 OutputRevision = 0;
    uint64 ReadingOutputRevision = 0;
    uint64 FailedOutputGeneration = 0;
    uint64 FailedOutputRevision = 0;
    [[nodiscard]] LUDUS_INLINE bool HasFailedOutput(uint64 generation, uint64 revision) const noexcept
    {
        return FailedOutputGeneration == generation && FailedOutputRevision == revision;
    }
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    bool IsAttached = false;
    QSize ReferenceSize{DEFAULT_RENDER_WIDTH, DEFAULT_RENDER_HEIGHT};
    QSize AppliedReference{0, 0};
    bool CanFitViewport = false;
    LUDUS_INLINE QSize GetReference(const Target& target) const noexcept
    {
        const QSize size = HasStepRequest == true ? StepReferenceSize : ReferenceSize;
        const bool canFit = HasStepRequest == true ? CanFitStep : CanFitViewport;
        return canFit == true ? target.FitReference(size) : size;
    }
    const Target& GetNextTarget() const noexcept
    {
        if (WaitingOrNull.Get() != nullptr)
        {
            return Waiting;
        }
        const renderer::RenderGraphCandidateState candidate = Activation.GetReport().Candidate;
        return candidate == renderer::RenderGraphCandidateState::Preparing ||
                       candidate == renderer::RenderGraphCandidateState::NeedsUpdate
                   ? Candidate
                   : Active;
    }
    bool IsResizeRejected = false;
    void ResolveTarget(Target& inoutTarget) const
    {
        const QSize reference = GetReference(inoutTarget);
        for (RenderGraphTarget& texture : inoutTarget.Catalogue.Targets)
        {
            format::Resource resolved{};
            if (renderer::ResolveRenderGraphResource(inoutTarget.Descriptions[texture.Resource],
                                                     static_cast<uint32>(reference.width()),
                                                     static_cast<uint32>(reference.height()),
                                                     resolved) == rhi::RasterStatus::Ready)
            {
                texture.Width = resolved.Width;
                texture.Height = resolved.Height;
                if (texture.Resource == inoutTarget.Resource)
                {
                    inoutTarget.Width = resolved.Width;
                    inoutTarget.Height = resolved.Height;
                }
            }
        }
    }
    bool IsInterfaceValid = false;
    /// Incremented per Attach; activation serials restart with every device session.
    uint64 Session = 0;
    QString TargetChoice;
    bool ShouldRetireTarget = false;
    QString RequestedPath;
    RenderGraphPreviewSource RequestedSource;
    QString RasterFallbackPath;
    QString AttemptedPackagePath;
    QString LoadProblem;
    bool ShouldForceRaster = false;
    bool ShouldReselectRenderer = false;
    UniquePtr<renderer::RenderGraphPackage> WaitingOrNull;
    Target Waiting;
    LightTransformerPreviewSetup WaitingModel;
    bool HasWaitingModel = false;
    Target Candidate;
    ViewportTraceToken CandidatePreparationTrace;
    ViewportTraceToken CandidateActivationTrace;

    void FinishCandidateTrace(const char* outcome) noexcept
    {
        EndViewportTrace(CandidatePreparationTrace, outcome);
        EndViewportTrace(CandidateActivationTrace, outcome);
        EndViewportTrace(Candidate.Source.EditTrace.Lifetime, outcome);
    }

    void TraceCandidateSetupReady() noexcept
    {
        EndViewportTrace(CandidatePreparationTrace, "ready");
        CandidateActivationTrace = BeginGraphEditStage(Candidate.Source.EditTrace, "Await graph activation");
    }
    Target Active;
    RenderGraphExtraction Extraction;
    /// Extraction.Items with per-draw values packed for each generation's uniform fields; see PackGenerationItems.
    PackedGenerationItems ActiveItems;
    PackedGenerationItems CandidateItems;
    /// What the graphs' input retention copies (RetainGraphInputs); State is never moved.
    GraphInputSources InputSources{Extraction, ActiveItems, CandidateItems};
    bool HasExtraction = false;
    uint64 UpdatedRevision = 0;
    /// RenderGraphExtraction::ContentRevision of the latest Update that a generation answered.
    uint64 UpdatedContentRevision = 0;
    /// The drawn graph accepted a changed World for a candidate, but still reads the records of an earlier one.
    bool HasMismatchedWorldData = false;
    rhi::RasterStatus ExtractionUpdateStatus = rhi::RasterStatus::NotReady;
    /// The candidate that refused UpdatedRevision while no generation drew. A candidate waiting for a scene keeps
    /// asking for one (NeedsUpdate); offering it the extraction it refused would only repeat the refusal, after
    /// rebuilding the scene, on every tick.
    uint64 RefusingCandidateSerial = 0;
    uint64 MaterialStatusRevision = 0;
    QString MaterialStatus;
    /// Live pass values of render scripts, and the passes that currently hold one.
    QVector<RenderGraphPassValue> PassValues;
    QVector<int32> ValuedPasses;
    QStringList RefusedPassValues;
    bool ArePassValuesDirty = false;
    /// A new generation waits for this revision, so its first frame already uses the live pass values.
    uint64 AwaitedValueRevision = 0;
    RenderGraphResultReader Results;
    GraphBufferReader DetectorCells;
    RenderGraphCompletedRender Completed;
    RenderGraphCompletedRender Presented;
    CpuGraphImage CpuImage;
    GraphPixelReader Pixels;
    QString PixelProblem;
    bool IsPaused = false;
    bool HasStepRequest = false;
    QSize StepReferenceSize;
    bool CanFitStep = false;
    [[nodiscard]] LUDUS_INLINE bool HasFrameInFlight() const noexcept
    {
        return HasOpenSubmission == true || IsAwaitingProducer == true || Reader.IsBusy() == true ||
               IsCopyingDisplay == true;
    }
    /// Completed submissions of every generation; never restarts.
    uint64 CompletedSerial = 0;
    uint64 OpenSubmissionGeneration = 0;
    uint64 OpenSubmissionRevision = 0;
    bool HasOpenSubmission = false;
    bool IsAwaitingProducer = false;
    QElapsedTimer ProducerTimer;
    int32 ProducerTimeoutMilliseconds = MAX_PRODUCER_MILLISECONDS;
    uint64 RenderedGeneration = 0;
    uint64 RenderedRevision = 0;
    /// Camera the submitted frame was prepared with; HasRenderedView is false when its revision was not retained.
    renderer::ViewDescription RenderedView{};
    bool HasRenderedView = false;
    bool HasRenderedScreenSpaceDiffuse = false;
    bool HasRenderedDynamicDiffuse = false;
    renderer::DeferredLightingSource LightingSource = renderer::DeferredLightingSource::None;
    WorldLightingFrame RenderedLighting;
    WorldLightingFrame PublishedLighting;
    [[nodiscard]] WorldLightingFrame DescribeOutputLighting() const
    {
        WorldLightingFrame lighting = RenderedLighting;
        lighting.HasProbeLightingOutput = OutputName.isEmpty() == true && HasRenderedView == true &&
                                          RenderedView.LightingView == renderer::DeferredLightingView::Final;
        return lighting;
    }
    /// Camera and bake inputs of accepted Update revisions, oldest first. A submission looks up the
    /// drawable revision, which may trail the latest Update.
    struct SubmittedView final
    {
        uint64 Revision = 0;
        renderer::ViewDescription View{};
        QByteArray BakeKey{};
        WorldSurfaceBakeMode BakeMode{};
        uint64 SequenceRevision = 0;
        RenderGraphWorldMembers Members{};
    };
    [[nodiscard]] static RenderGraphWorldMembers MakeMembers(const RenderGraphExtraction& extraction)
    {
        return
        {
            .Objects = extraction.Scene.Objects,
            .AnalyticSurfaces = extraction.Scene.AnalyticSurfaces,
            .Voxels = extraction.Scene.Voxels,
            .Fields = extraction.Scene.DistanceFields,
        };
    }
    /// Objects of the submitted frame's revision and of the latest Update, which the graph may have refused.
    RenderGraphWorldMembers RenderedMembers;
    RenderGraphWorldMembers UpdatedMembers;
    /// Objects that a graph extraction of this revision was made from, or null when they were not retained.
    [[nodiscard]] const RenderGraphWorldMembers* FindMembersOrNull(uint64 revision) const noexcept
    {
        if (revision == 0)
        {
            return nullptr;
        }
        if (revision == UpdatedRevision)
        {
            return &UpdatedMembers;
        }
        for (const SubmittedView& submitted : SubmittedViews)
        {
            if (submitted.Revision == revision)
            {
                return &submitted.Members;
            }
        }
        return HasRenderedView == true && revision == RenderedRevision ? &RenderedMembers : nullptr;
    }
    /// Covers the camera revisions a pending preparation can trail during navigation.
    static constexpr usize MAX_SUBMITTED_VIEWS = 16;
    FixedArray<SubmittedView, MAX_SUBMITTED_VIEWS> SubmittedViews;
    void RecordSubmittedView(const RenderGraphExtraction& extraction, const renderer::ViewDescription& view)
    {
        const uint64 revision = extraction.Revision;
        SubmittedView submitted
        {
            .Revision = revision,
            .View = view,
            .SequenceRevision = extraction.SequenceRevision,
            .Members = MakeMembers(extraction),
        };
        if (extraction.SurfaceBake.isNull() == false && extraction.SurfaceBake->ProbeAtlas.Pixels.isEmpty() == false)
        {
            submitted.BakeKey = extraction.SurfaceBake->LightingKey;
            submitted.BakeMode = extraction.SurfaceBake->Mode;
        }
        if (SubmittedViews.IsEmpty() == false && SubmittedViews.GetLast().Revision == revision)
        {
            SubmittedViews.GetLast() = Move(submitted);
            return;
        }
        if (SubmittedViews.IsFull() == true)
        {
            SubmittedViews.RemoveAt(0);
        }
        static_cast<void>(SubmittedViews.TryAdd(Move(submitted)));
    }
    /// Find the view of a drawable revision; older revisions can no longer become drawable and are dropped.
    [[nodiscard]] bool FindSubmittedView(uint64 revision, SubmittedView& outView) noexcept
    {
        for (usize index = 0; index < SubmittedViews.GetSize(); ++index)
        {
            if (SubmittedViews[index].Revision == revision)
            {
                outView = SubmittedViews[index];
                for (usize dropped = 0; dropped < index; ++dropped)
                {
                    SubmittedViews.RemoveAt(0);
                }
                return true;
            }
        }
        return false;
    }
    /// Texture inspection owns a GPU snapshot; band readback can overlap later frames.
    RenderTargetReader Inspector;
    QString InspectedName;
    bool IsInspectionRequested = false;
    bool IsInspectionEnabled = true;
    QElapsedTimer InspectionTimer;
    float64 InspectionCpuMilliseconds = 0;
    /// Limit automatic diagnostic snapshots to four per second during navigation.
    static constexpr int64 INSPECTION_INTERVAL_MILLISECONDS = 250;
    TextureFrame InspectingFrame;
    /// Ray path inspection: while frozen the live graph keeps Extraction as it was at the freeze.
    bool IsFrozen = false;
    RayPathFreeze Freeze;
    QString StaleReason;
    /// Latest camera and extraction supplied while frozen, applied by ThawRayPaths.
    renderer::ViewDescription LiveView{};
    uint64 LiveRevision = 0;
    RenderGraphExtraction PendingExtraction;
    bool HasPendingExtraction = false;
    /// World Data supplied while frozen. It belongs to the World of PendingExtraction.
    QVector<WorldDataRecordSet> PendingWorldData;
    bool HasPendingWorldData = false;
    bool HasPendingFailedWorldData = false;
    void ApplyDeferredWorldData()
    {
        if (HasPendingWorldData == true)
        {
            HasFailedWorldData = HasPendingFailedWorldData;
            WorldData.SetRecords(PendingWorldData);
            PendingWorldData.clear();
            HasPendingWorldData = false;
        }
    }
    /// Whether the World in Extraction waits for its records.
    [[nodiscard]] bool IsAwaitingWorldData() const noexcept
    {
        return HasExtraction == true && Extraction.ContentRevision != UpdatedContentRevision &&
               WorldData.IsAwaitingOffer() == true;
    }
    /// The next Update binds a World and its records together. Until they are ready and accepted, the previous pair
    /// stays. Another view of the drawn World needs no new records.
    [[nodiscard]] bool CanDrawExtraction() const noexcept
    {
        return Extraction.ContentRevision == UpdatedContentRevision ||
               (HasFailedWorldData == false && WorldData.CanUpdate() == true);
    }
    /// A step and a ray-path inspection are exclusive. Both keep later World edits for the next live frame.
    void ApplyDeferredInputs()
    {
        if (HasPendingExtraction == true)
        {
            Extraction = PendingExtraction;
            HasExtraction = Extraction.Revision != 0;
            PendingExtraction = {};
            HasPendingExtraction = false;
        }
        ApplyDeferredWorldData();
        // Revisions only grow, so a camera supplied after the last extraction carries a newer one.
        if (LiveRevision != 0 && LiveRevision != Extraction.Revision)
        {
            Extraction.View = LiveView;
            Extraction.Revision = LiveRevision;
        }

        LiveRevision = 0;
    }
    void FinishStep()
    {
        if (HasStepRequest == true)
        {
            HasStepRequest = false;
            ApplyDeferredInputs();
        }
    }
    RayPathCapture Capture;
};

RenderGraphPreview::RenderGraphPreview(BorrowedView<const uint8> interfaceIdentity,
                                       const rhi::RasterShaderDescription& compositeVertex,
                                       const rhi::RasterShaderDescription& compositeFragment,
                                       QObject* parentOrNull)
    : QObject(parentOrNull)
{
    mState.Reset(new (std::nothrow) State);
    LUDUS_REQUIRE(mState.Get() != nullptr);
    mState->IsInterfaceValid =
        interfaceIdentity.IsValid() == true && interfaceIdentity.GetSize() == format::IDENTITY_BYTES;
    for (usize i = 0; mState->IsInterfaceValid == true && i < format::IDENTITY_BYTES; ++i)
    {
        mState->Interface[i] = interfaceIdentity[i];
    }
    mState->CompositeVertex = compositeVertex;
    mState->CompositeFragment = compositeFragment;
}

bool RenderGraphPreview::AdmitNamedUniforms(BorrowedView<const uint8> vertexIdentity)
{
    if (vertexIdentity.IsValid() == false || vertexIdentity.GetSize() != format::IDENTITY_BYTES)
    {
        return false;
    }
    for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
    {
        mState->VertexInterface[i] = vertexIdentity[i];
    }
    mState->CanAdmitNamedUniforms = true;
    return true;
}

RenderGraphPreview::~RenderGraphPreview()
{
    // Same release order as Detach, without notifying observers during destruction.
    mState->FinishCandidateTrace("preview destroyed");
    EndViewportTrace(mState->Waiting.Source.EditTrace.Lifetime, "preview destroyed");
    EndViewportTrace(mState->Active.Source.EditTrace.Lifetime, "preview destroyed");
    mState->Capture.Reset();
    mState->Display.Reset();
    mState->Reader.Release();
    mState->Pixels.Reset();
    mState->Inspector.Release();
    mState->WorldData.Release();
    mState->Activation.Reset();
}

bool RenderGraphPreview::Attach(rhi::DeviceHandle device, rhi::SurfaceHandle surface)
{
    State& state = *mState;
    if (state.IsAttached == true || state.IsInterfaceValid == false)
    {
        return false;
    }
    if (initializeActivation(device) == false)
    {
        return false;
    }
    state.Display.Initialize(device, state.CompositeVertex, state.CompositeFragment);
    state.Device = device;
    state.Surface = surface;
    state.IsResizeRejected = false;
    state.IsAttached = true;
    if (state.ReferenceSize.isEmpty() == false)
    {
        static_cast<void>(state.Activation.Resize(static_cast<uint32>(state.ReferenceSize.width()),
                                                  static_cast<uint32>(state.ReferenceSize.height())));
        state.AppliedReference = state.ReferenceSize;
    }
    ++state.Session;
    mStatus.clear();
    // Re-evaluate the enabled logical device, including a change of API or adapter.
    if (state.RequestedPath.isEmpty() == false)
    {
        static_cast<void>(Load(state.RequestedPath, state.RasterFallbackPath, state.RequestedSource));
    }
    Q_EMIT Changed();
    return true;
}

bool RenderGraphPreview::initializeActivation(rhi::DeviceHandle device)
{
    State& state = *mState;
    const rhi::RasterStatus initialized =
        state.Activation.Initialize(device,
                                    {state.Interface.GetData(), state.Interface.GetSize()},
                                    state.CompositeVertex,
                                    state.CompositeFragment);
    if (initialized != rhi::RasterStatus::Ready)
    {
        setStatus(QStringLiteral("The preview could not bind the viewport device (%1).")
                      .arg(DescribeRasterStatus(initialized)));
        return false;
    }
    // An input without World Data reads an empty set, which keeps the graph drawable; GetDisplayStatus says so.
    state.Activation.SetMissingExternalInput(renderer::RenderGraphMissingExternalInput::UseEmpty);
    // Later generations adopt the requested recording mode when they activate.
    static_cast<void>(state.Activation.SetExecution(state.Execution));
    state.IsExecutionPending = state.Execution != renderer::RenderGraphExecution::Direct;
    // A large World's ray scene then copies its inputs on the renderer's worker instead of this thread.
    state.Activation.SetInputRetention(
    {
        .ContextOrNull = &state.InputSources,
        .RetainOrNull = &RetainGraphInputs,
        .ReleaseOrNull = &ReleaseGraphInputs,
    });
    if (state.CanAdmitNamedUniforms == true)
    {
        const rhi::RasterStatus admitted =
            state.Activation.AdmitNamedUniforms({state.VertexInterface.GetData(), state.VertexInterface.GetSize()});
        if (admitted != rhi::RasterStatus::Ready)
        {
            state.Activation.Reset();
            setStatus(QStringLiteral("The preview could not accept per-draw values by name (%1).")
                          .arg(DescribeRasterStatus(admitted)));
            return false;
        }
    }
    return true;
}

void RenderGraphPreview::BeginTargetSession(const QString& choice)
{
    State& state = *mState;
    state.Pixels.Reset();
    state.PixelProblem.clear();
    state.FinishStep();
    ++state.OutputRevision;
    ++state.Session;
    state.TargetChoice = choice;
    state.ShouldRetireTarget = state.IsAttached;
    state.PassValues.clear();
    state.ArePassValuesDirty = true;
    dropResults();
    state.RequestedPath.clear();
    state.RasterFallbackPath.clear();
    state.RequestedSource = {};
    state.ShouldReselectRenderer = false;
    state.WaitingOrNull.Reset();
    state.Waiting = {};
    state.LoadProblem.clear();
    state.HasExtraction = false;
    state.UpdatedRevision = 0;
    state.UpdatedContentRevision = 0;
    state.HasMismatchedWorldData = false;
    state.FailedOutputGeneration = 0;
    state.FailedOutputRevision = 0;
    state.IsInspectionRequested = false;
    state.IsResizeRejected = false;
    state.OutputName.clear();
    state.HasPendingExtraction = false;
    state.PendingExtraction = {};
    state.ApplyDeferredWorldData();
    state.Capture.Reset();
    state.IsFrozen = false;
    state.Freeze = {};
    mHasPresentedView = false;
    Q_EMIT RayPathCaptureChanged();
    Q_EMIT Changed();
}

bool RenderGraphPreview::CanCaptureTarget() const noexcept
{
    const State& state = *mState;
    return state.TargetChoice.isEmpty() == true ||
           (state.ShouldForceRaster == false && state.Active.IsDiagnostic == false &&
            state.ShouldRetireTarget == false && HasPresentedCatalogue() == true &&
            state.RequestedPath == state.Active.PackagePath && state.RequestedPath.isEmpty() == false &&
            state.RequestedSource.RuntimeIdentity == state.Active.Source.RuntimeIdentity);
}

void RenderGraphPreview::retainTargetImage() noexcept
{
    State& state = *mState;
    if (state.HasGpuFrame == false || state.TargetChoice.isEmpty() == true || HasFailedDevice() == true)
    {
        return;
    }
    // World open destroys the old viewport device. Only here, before its lease ends, copy
    // the completed display slot so the next device can show it while preparing its first frame.
    rhi::ReadbackTicket ticket;
    rhi::RasterStatus status = state.Display.RequestShownReadback(ticket);
    if (status != rhi::RasterStatus::Pending)
    {
        return;
    }
    constexpr int64 DETACH_COPY_BUDGET_MILLISECONDS = 100;
    QElapsedTimer elapsed;
    elapsed.start();
    while (status == rhi::RasterStatus::Pending && elapsed.elapsed() < DETACH_COPY_BUDGET_MILLISECONDS)
    {
        threading::YieldThread();
        status = rhi::GetStatus(state.Device, ticket);
    }
    if (status == rhi::RasterStatus::Ready)
    {
        QImage image(state.Display.GetShownSize(), QImage::Format_RGBA8888);
        if (image.isNull() == false &&
            rhi::CopyReadback(state.Device, ticket, image.bits(), static_cast<usize>(image.sizeInBytes())) ==
                rhi::RasterStatus::Ready)
        {
            mImage = Move(image);
            mImageOrigin = mPublishedOrigin;
            state.HasGpuFrame = false;
        }
    }
    static_cast<void>(rhi::Release(state.Device, ticket));
}

void RenderGraphPreview::Detach() noexcept
{
    State& state = *mState;
    if (state.IsAttached == false)
    {
        return;
    }
    if (HasFailedDevice() == true)
    {
        state.LoadProblem.clear();
    }
    state.Pixels.Reset();
    state.PixelProblem.clear();
    state.FinishStep();
    state.Trace.Cancel("preview detached");
    state.FinishCandidateTrace("preview detached");
    EndViewportTrace(state.Active.Source.EditTrace.Lifetime, "preview detached");
    // The capture graph lives on this device too; decoded results stay for the inspector.
    state.Capture.Release(QStringLiteral("The viewport device stopped before the capture finished."));
    if (state.IsFrozen == true)
    {
        markRayPathStale(QStringLiteral("The viewport device stopped; capture again after it restarts."));
    }
    retainTargetImage();
    // Drop the export, result and inspection consumers before the generations that own their storage.
    dropResults();
    state.ValuedPasses.clear();
    state.ArePassValuesDirty = true;
    state.AwaitedValueRevision = 0;
    state.Display.Reset();
    state.IsCopyingDisplay = false;
    state.HasPendingPreparation = false;
    state.Reader.Release();
    state.Statistics.Reset();
    state.SlowFrames.Reset();
    state.FrameTimer.invalidate();
    state.HasSlowFrames = false;
    state.ReadbackTimer.invalidate();
    state.Inspector.Release();
    state.InspectionTimer.invalidate();
    state.WorldData.Release();
    state.Activation.Reset();
    state.Device = {};
    state.Surface = {};
    state.IsAttached = false;
    state.ShouldRetireTarget = false;
    state.Candidate = {};
    state.Active = {};
    state.UpdatedRevision = 0;
    state.HasOpenSubmission = false;
    state.IsAwaitingProducer = false;
    state.ProducerTimer.invalidate();
    Q_EMIT Changed();
}

bool RenderGraphPreview::IsAttached() const noexcept
{
    return mState->IsAttached;
}

void RenderGraphPreview::SetForceRaster(bool shouldForceRaster)
{
    State& state = *mState;
    if (state.ShouldForceRaster != shouldForceRaster)
    {
        state.ShouldForceRaster = shouldForceRaster;
        state.ShouldReselectRenderer = state.RequestedPath.isEmpty() == false;
        Q_EMIT Changed();
    }
}
bool RenderGraphPreview::ShouldForceRaster() const noexcept
{
    return mState->ShouldForceRaster;
}
void RenderGraphPreview::SetExecution(renderer::RenderGraphExecution execution)
{
    State& state = *mState;
    if (state.Execution == execution)
    {
        return;
    }
    state.Execution = execution;
    state.IsExecutionPending = state.IsAttached == true;
    if (state.IsExecutionPending == false)
    {
        state.Statistics.SetExecution({});
    }
    Q_EMIT Changed();
}
renderer::RenderGraphExecution RenderGraphPreview::GetExecution() const noexcept
{
    return mState->Execution;
}
renderer::RenderGraphExecutionReport RenderGraphPreview::GetExecutionReport() const noexcept
{
    const renderer::RenderGraph* graphOrNull = mState->Activation.GetActiveOrNull();
    if (graphOrNull == nullptr)
    {
        renderer::RenderGraphExecutionReport report{};
        report.Execution = renderer::RenderGraphExecution::Direct;
        return report;
    }
    return graphOrNull->GetExecutionReport();
}
RenderGraphPreviewLoad RenderGraphPreview::Load(const QString& runtimePackagePath,
                                                const QString& rasterFallbackPath,
                                                const RenderGraphPreviewSource& source)
{
    State& state = *mState;
    if (state.HasStepRequest == true && state.ShouldReselectRenderer == false)
    {
        state.FinishStep();
        state.PixelProblem = QStringLiteral("The configuration changed. Step the replacement when it is ready.");
    }
    state.RequestedPath = runtimePackagePath;
    state.RequestedSource = source;
    state.RasterFallbackPath = rasterFallbackPath;
    state.LoadProblem.clear();
    const auto rejectLoad = [this, &state](RenderGraphPreviewLoad result, const QString& reason) {
        state.LoadProblem = reason;
        mStatus = reason;
        Q_EMIT Changed();
        return result;
    };
    state.ShouldReselectRenderer = false;
    if (state.WaitingOrNull.Get() != nullptr &&
        state.Waiting.Source.EditTrace.CandidateId != source.EditTrace.CandidateId)
    {
        EndViewportTrace(state.Waiting.Source.EditTrace.Lifetime, "superseded before staging");
    }
    state.WaitingOrNull.Reset();
    UniquePtr<renderer::RenderGraphPackage> package;
    QByteArray decodedRuntimeIdentity;
    const auto readPackage = [&rejectLoad, &package, &decodedRuntimeIdentity](const QString& path) {
        QFile file(path);
        if (QFileInfo(path).isFile() == false || QFileInfo(path).size() > MAX_PACKAGE_BYTES ||
            file.open(QIODevice::ReadOnly) == false)
        {
            return rejectLoad(RenderGraphPreviewLoad::Unreadable,
                              QStringLiteral("No readable runtime generation at %1; cook the runtime first.")
                                  .arg(QFileInfo(path).fileName()));
        }
        const QByteArray bytes = file.read(MAX_PACKAGE_BYTES + 1);
        if (bytes.size() > MAX_PACKAGE_BYTES)
        {
            return rejectLoad(RenderGraphPreviewLoad::Unreadable,
                              QStringLiteral("The runtime generation exceeds the 16 MiB runtime bound."));
        }
        decodedRuntimeIdentity = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        package.Reset(new (std::nothrow) renderer::RenderGraphPackage);
        if (package.Get() == nullptr)
        {
            return rejectLoad(RenderGraphPreviewLoad::Failed,
                              QStringLiteral("The runtime generation could not be allocated."));
        }
        const renderer::RenderGraphPackageStatus decoded =
            package->Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())});
        if (decoded != renderer::RenderGraphPackageStatus::Ready)
        {
            return rejectLoad(RenderGraphPreviewLoad::Malformed,
                              QStringLiteral("The runtime generation was rejected (%1); the shown frame is kept.")
                                  .arg(DescribePackageStatus(decoded)));
        }
        return RenderGraphPreviewLoad::Staged;
    };
    const bool hasDistinctFallback = rasterFallbackPath.isEmpty() == false && rasterFallbackPath != runtimePackagePath;
    // A broken or missing project package must not prevent an explicit switch to the engine's raster package.
    const bool isForceFallback = state.ShouldForceRaster == true && hasDistinctFallback == true;
    QString selectedPath = isForceFallback == true ? rasterFallbackPath : runtimePackagePath;
    state.AttemptedPackagePath = selectedPath;
    RenderGraphPreviewLoad loaded = readPackage(selectedPath);
    if (loaded != RenderGraphPreviewLoad::Staged)
    {
        return loaded;
    }
    QString rendererStatus = QStringLiteral("Raster renderer.");
    const bool hasRayTracingPass = renderer::UsesRayTracing(package->GetPlan());
    bool shouldUseFallback = isForceFallback;
    if (state.ShouldForceRaster == true && isForceFallback == false && hasRayTracingPass == true)
    {
        if (rasterFallbackPath.isEmpty() == true)
        {
            return rejectLoad(
                RenderGraphPreviewLoad::Unsupported,
                QStringLiteral("Force raster needs the engine's default raster package, which this editor build "
                               "does not have. Turn Force raster off to draw the selected render graph."));
        }
        shouldUseFallback = true;
    }
    QString rayRendererStatus;
    bool hasNativeRayPipelineRequirement = false;
    if (hasRayTracingPass == true && state.ShouldForceRaster == false)
    {
        const bool hasNativeRayQueries = renderer::RequiresHardwareRayTracing(package->GetPlan());
        hasNativeRayPipelineRequirement = renderer::RequiresNativeRayPipeline(package->GetPlan());
        renderer::RenderGraphRenderer selected = hasNativeRayQueries == true
                                                     ? renderer::RenderGraphRenderer::HardwareRayTracing
                                                     : renderer::RenderGraphRenderer::ComputeRayTracing;
        if (state.IsAttached == true && hasNativeRayQueries == true)
        {
            const rhi::RasterStatus status =
                renderer::SelectRenderGraphRenderer(state.Device, renderer::RenderGraphPreference::Automatic, selected);
            if (status != rhi::RasterStatus::Ready)
            {
                return rejectLoad(RenderGraphPreviewLoad::Failed,
                                  QStringLiteral("Renderer selection failed (%1); the shown frame is kept.")
                                      .arg(DescribeRasterStatus(status)));
            }
        }
        if (state.IsAttached == true && hasNativeRayPipelineRequirement == true &&
            selected == renderer::RenderGraphRenderer::HardwareRayTracing)
        {
            rhi::RayCapabilities capabilities;
            const rhi::RasterStatus status = rhi::GetRayCapabilities(state.Device, capabilities);
            if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Unsupported)
            {
                return rejectLoad(RenderGraphPreviewLoad::Failed,
                                  QStringLiteral("Renderer selection failed (%1); the shown frame is kept.")
                                      .arg(DescribeRasterStatus(status)));
            }
            if (capabilities.RayPipelines == false)
            {
                selected = renderer::RenderGraphRenderer::Raster;
            }
        }
        if (selected == renderer::RenderGraphRenderer::Raster)
        {
            if (rasterFallbackPath.isEmpty() == true || state.TargetChoice.isEmpty() == false)
            {
                return rejectLoad(
                    RenderGraphPreviewLoad::Unsupported,
                    hasNativeRayPipelineRequirement == true
                        ? QStringLiteral("The hardware RT pipeline is unavailable on this GPU/API. "
                                         "Build the authored raster fallback or open the World on a "
                                         "device with native ray stages and function tables.")
                        : QStringLiteral("NativeQuery requires inline ray queries, unavailable on this GPU/API. "
                                         "Open the raster fallback or select Compute BVH."));
            }
            shouldUseFallback = true;
        }
        else
        {
            rayRendererStatus = hasNativeRayPipelineRequirement == true
                                    ? QStringLiteral("Hardware RT pipeline renderer (native ray stages).")
                                : hasNativeRayQueries == true
                                    ? QStringLiteral("Compute raytracing renderer (native hardware BVH queries).")
                                    : QStringLiteral("Compute raytracing renderer (shader traversal).");
        }
    }
    if (shouldUseFallback == true)
    {
        state.AttemptedPackagePath = rasterFallbackPath;
        if (selectedPath != rasterFallbackPath)
        {
            loaded = readPackage(rasterFallbackPath);
            if (loaded != RenderGraphPreviewLoad::Staged)
            {
                return loaded;
            }
        }
        if (renderer::UsesRayTracing(package->GetPlan()) == true)
        {
            return rejectLoad(RenderGraphPreviewLoad::Unsupported,
                              QStringLiteral("The raster fallback contains a raytracing pass; it was rejected."));
        }
        selectedPath = rasterFallbackPath;
    }
    if (state.ShouldForceRaster == true)
    {
        rendererStatus = selectedPath == rasterFallbackPath
                             ? QStringLiteral("Raster renderer (Force raster: engine default raster graph).")
                             : QStringLiteral("Raster renderer. Force raster has no engine default raster package in "
                                              "this editor build, so the selected render graph is drawn.");
    }
    else if (shouldUseFallback == true)
    {
        rendererStatus =
            hasNativeRayPipelineRequirement == true
                ? QStringLiteral("Raster renderer (hardware RT pipeline unavailable on this GPU/API).")
                : QStringLiteral(
                      "Raster renderer (NativeQuery requires inline ray queries, unavailable on this GPU/API).");
    }
    else if (rayRendererStatus.isEmpty() == false)
    {
        rendererStatus = rayRendererStatus;
    }
    // Force raster could replace any requested graph other than the engine default itself.
    const bool canUseRasterFallback = shouldUseFallback == false && hasDistinctFallback == true;
    // Denoising only filters the image. Without the optional denoiser, preview the graph as if its
    // Denoise nodes were disabled rather than show nothing; staging would otherwise reject it.
    if (renderer::RequiresDenoising(package->GetPlan()) == true && renderer::IsDenoisingAvailable() == false)
    {
        package->BypassDenoising();
        rendererStatus += QStringLiteral(" Denoise skipped: this editor was set up without the optional OIDN "
                                         "denoiser, so the preview is unfiltered.");
    }
    // The editor shows an exported color result; presentation surfaces belong to the game host.
    const renderer::RenderGraphPlan plan = package->GetPlan();
    State::Target target;
    target.ResourceCount = plan.Resources.GetSize();
    target.RendererStatus = rendererStatus;
    target.CanUseRasterFallback = canUseRasterFallback;
    bool hasTarget = false;
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        const format::Resource& resource = plan.Resources[i];
        target.Descriptions[i] = resource;
        if (resource.IsSurface == 1)
        {
            return rejectLoad(RenderGraphPreviewLoad::Unsupported,
                              QStringLiteral("This configuration renders to a presentation surface. Preview an Export "
                                             "(ColorTexture) root; Present roots run in the game host."));
        }
        if (hasTarget == false && resource.IsExported == 1 && resource.Kind == format::Aspect::Color)
        {
            target.Resource = static_cast<uint32>(i);
            target.Width = resource.Width;
            target.Height = resource.Height;
            hasTarget = true;
        }
    }
    if (hasTarget == false)
    {
        return rejectLoad(RenderGraphPreviewLoad::Unsupported,
                          QStringLiteral("This configuration exports no color texture for the preview to show."));
    }
    for (usize count = plan.Passes.GetSize(); count > 0; --count)
    {
        const format::Pass& pass = plan.Passes[count - 1];
        if (pass.Color < plan.Resources.GetSize() &&
            plan.Resources[pass.Color].Backing == plan.Resources[target.Resource].Backing)
        {
            target.HasRasterExposure = pass.Program == format::Technique::ColorAndDepth && pass.ToneMappingExposure > 0;
            target.RasterToneMappingExposure = target.HasRasterExposure == true ? pass.ToneMappingExposure : 0;
            target.RasterToneCurve = pass.ToneMappingCurve == format::DisplayCurve::PbrNeutral
                                         ? renderer::ToneCurve::PbrNeutral
                                         : renderer::ToneCurve::Reinhard;
            target.HasLightingViews = pass.Program == format::Technique::ColorAndDepth;
            break;
        }
    }
    for (uint32 resource = 0; resource < target.CaptureProblems.GetSize(); ++resource)
    {
        target.CaptureProblems[resource] = renderer::FindRenderGraphCaptureProblem(plan, resource);
    }
    target.HasDefaultRasterLighting = target.HasLightingViews == true && selectedPath == GetDefaultRenderGraphRuntime();
    target.Cameras = static_cast<uint32>(plan.Description.CameraCount);
    for (uint32 pass = 0; pass < plan.Passes.GetSize() && target.RayPassCount < target.RayPasses.GetSize(); ++pass)
    {
        if (plan.Passes[pass].Program == format::Technique::RayTracing)
        {
            target.RayPasses[target.RayPassCount++] = pass;
        }
    }
    // Names are optional: a missing or stale sidecar only leaves numeric texture names.
    QFile names(GetTargetNamesPath(selectedPath));
    const QByteArray namesDocument =
        names.open(QIODevice::ReadOnly) == true ? names.read(MAX_PACKAGE_BYTES) : QByteArray();
    target.Catalogue =
        MakeTargetCatalogue(plan, package->GetGenerationIdentity(), namesDocument, decodedRuntimeIdentity);
    target.IsDiagnostic = state.ShouldForceRaster;
    target.OriginName =
        selectedPath == GetDefaultRenderGraphRuntime() ? QStringLiteral("Engine default") : selectedPath;
    target.PackagePath = Move(selectedPath);
    target.RuntimeIdentity = decodedRuntimeIdentity;
    const BorrowedView<const uint8> generationIdentity = package->GetGenerationIdentity();
    target.GenerationIdentity = QByteArray(reinterpret_cast<const char*>(generationIdentity.GetDataOrNull()),
                                           static_cast<qsizetype>(generationIdentity.GetSize()));
    if (target.PackagePath == runtimePackagePath && target.GenerationIdentity.toHex() == source.Generation &&
        source.Generation.isEmpty() == false && decodedRuntimeIdentity == source.RuntimeIdentity)
    {
        target.Source = source;
    }
    else
    {
        EndViewportTrace(source.EditTrace.Lifetime, "selected package does not match built candidate");
        if (state.TargetChoice.isEmpty() == false && shouldUseFallback == false &&
            runtimePackagePath != GetDefaultRenderGraphRuntime())
        {
            return rejectLoad(
                RenderGraphPreviewLoad::Malformed,
                QStringLiteral("The runtime differs from the selected build. Use Build & Preview again."));
        }
    }
    LightTransformerPreviewSetup model;
    const bool hasModel = package->HasLightTransformer();
    if (hasModel == true)
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        QString modelError;
        const QString modelDirectory = source.ModelDirectory.isEmpty() == false
                                           ? source.ModelDirectory
                                           : QFileInfo(runtimePackagePath).absolutePath();
        if (ReadLightTransformerPreviewSetup(modelDirectory, model, modelError) == false)
        {
            return rejectLoad(RenderGraphPreviewLoad::Unreadable, modelError);
        }
        model.Description.EncoderShader = ludus::shaders::renderer_light_transformer_encoder::Compute();
#else
        return rejectLoad(RenderGraphPreviewLoad::Unsupported,
                          QStringLiteral("Light Transformer requires a native Metal or Vulkan preview. Select a raster "
                                         "template for this device."));
#endif
    }
    state.WaitingModel = Move(model);
    state.WaitingModel.BindAssets();
    state.HasWaitingModel = hasModel;
    state.Waiting = target;
    state.WaitingOrNull.Swap(package);
    if (state.IsAttached == false)
    {
        setStatus(QStringLiteral("Runtime generation decoded; start the World viewport to provide the preview "
                                 "device."));
        return RenderGraphPreviewLoad::Waiting;
    }
    if (state.ShouldRetireTarget == true || state.ReferenceSize.isEmpty() == true || state.Reader.IsBusy() == true ||
        state.Inspector.IsSourcePending() == true || state.IsAwaitingProducer == true)
    {
        return RenderGraphPreviewLoad::Staged;
    }
    return stage();
}

RenderGraphPreviewLoad RenderGraphPreview::stage()
{
    State& state = *mState;
    state.IsResizeRejected = false;
    const bool hasModel = state.HasWaitingModel;
    if (state.Candidate.Source.EditTrace.CandidateId != state.Waiting.Source.EditTrace.CandidateId)
    {
        state.FinishCandidateTrace("superseded before activation");
    }
    EndViewportTrace(state.CandidatePreparationTrace, "replaced");
    EndViewportTrace(state.CandidateActivationTrace, "replaced");
    state.CandidateActivationTrace = {};
    state.CandidatePreparationTrace =
        BeginGraphEditStage(state.Waiting.Source.EditTrace, "Prepare graph pipelines (observed)");
    // Stage can precede the next resize tick. Use the incoming plan's reference without resizing the
    // drawing graph, even when switching between two graphs with different per-pixel storage needs.
    state.ResolveTarget(state.Waiting);
    const QSize reference = state.GetReference(state.Waiting);
    const renderer::LightTransformerModelDescription* modelOrNull =
        hasModel == true ? &state.WaitingModel.Description : nullptr;
    const rhi::RasterStatus staged = state.Activation.StageAtSize(Move(state.WaitingOrNull),
                                                                  static_cast<uint32>(reference.width()),
                                                                  static_cast<uint32>(reference.height()),
                                                                  modelOrNull);
    if (IsAccepted(staged) == true)
    {
        state.AppliedReference = reference;
    }
    state.WaitingModel = {};
    state.HasWaitingModel = false;
    state.WaitingOrNull.Reset();
    const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
    state.Candidate = state.Waiting;
    state.Candidate.Serial = report.CandidateGeneration;
    mStatus.clear();
    Q_EMIT Changed();
    if (report.Candidate == renderer::RenderGraphCandidateState::RestartRequired)
    {
        state.FinishCandidateTrace("restart required");
        return RenderGraphPreviewLoad::RestartRequired;
    }
    if (IsAccepted(staged) == false)
    {
        state.FinishCandidateTrace("renderer preparation failed");
        if (hasModel == true)
        {
            setStatus(QStringLiteral("Trained-model setup was rejected (%1). Re-export encoder.llte and decoder.lltd "
                                     "together, check the fixed training scale and maximum_buffer_bytes in "
                                     "light_transformer/model.json, then preview again. The shown frame is kept.")
                          .arg(DescribeRasterStatus(staged)));
        }
        return RenderGraphPreviewLoad::Failed;
    }
    return RenderGraphPreviewLoad::Staged;
}

void RenderGraphPreview::SetOutputTarget(const QString& name)
{
    if (mState->OutputName != name)
    {
        mState->OutputName = name;
        ++mState->OutputRevision;
        mState->FailedOutputGeneration = 0;
        mState->FailedOutputRevision = 0;
        // Redraw the current extraction; keep the last complete image during the new read.
        mPresentedSession = 0;
        Q_EMIT Changed();
    }
}
const QString& RenderGraphPreview::GetRequestedPackagePath() const noexcept
{
    return mState->RequestedPath;
}
bool RenderGraphPreview::IsLoadingOrDrawing(const QString& runtimePackagePath, const QString& rasterFallbackPath) const
{
    const State& state = *mState;
    const renderer::RenderGraphCandidateState candidate = state.Activation.GetReport().Candidate;
    if (state.RequestedPath != runtimePackagePath || state.RasterFallbackPath != rasterFallbackPath ||
        state.LoadProblem.isEmpty() == false || state.IsResizeRejected == true || HasFailedDevice() == true ||
        candidate == renderer::RenderGraphCandidateState::Failed ||
        candidate == renderer::RenderGraphCandidateState::RestartRequired)
    {
        return false;
    }
    const State::Target& target = state.GetNextTarget();
    if (target.PackagePath != runtimePackagePath || target.RuntimeIdentity.isEmpty() == true)
    {
        return false;
    }
    // A package cooked again at the same path is another input.
    QFile file(runtimePackagePath);
    QCryptographicHash identity(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) == true && file.size() <= MAX_PACKAGE_BYTES &&
           identity.addData(&file) == true && identity.result().toHex() == target.RuntimeIdentity;
}
const QString& RenderGraphPreview::GetActivePackagePath() const noexcept
{
    return mState->Active.PackagePath;
}
bool RenderGraphPreview::CanSwitchToRasterFallback() const noexcept
{
    const State& state = *mState;
    return state.IsAttached == true && state.ShouldForceRaster == false && state.Active.Serial != 0 &&
           state.Active.CanUseRasterFallback == true && state.Active.PackagePath == state.RequestedPath;
}
bool RenderGraphPreview::TakeSlowFrameSuggestion()
{
    State& state = *mState;
    if (CanSwitchToRasterFallback() == false || state.SuggestedFallbackPath == state.Active.PackagePath)
    {
        return false;
    }
    state.SuggestedFallbackPath = state.Active.PackagePath;
    return true;
}
void RenderGraphPreview::SetSlowFrameMilliseconds(float64 milliseconds) noexcept
{
    mState->SlowFrames.SetThresholdMilliseconds(milliseconds);
}
const QString& RenderGraphPreview::GetRasterFallbackPath() const noexcept
{
    return mState->RasterFallbackPath;
}
const QString& RenderGraphPreview::GetAttemptedPackagePath() const noexcept
{
    return mState->AttemptedPackagePath;
}
bool RenderGraphPreview::HasRasterRecovery() const
{
    const State& state = *mState;
    return state.ShouldForceRaster == false && state.RequestedPath.isEmpty() == false &&
           state.RequestedPath != state.RasterFallbackPath && state.AttemptedPackagePath != state.RasterFallbackPath &&
           state.Active.PackagePath != state.RasterFallbackPath && HasReadableRasterFallback() == true;
}
QString RenderGraphPreview::GetRejectedObjectName(const renderer::RenderGraphReport& report) const
{
    if (report.SceneDiagnostics.AnalyticError != renderer::AnalyticSurfaceError::None)
    {
        for (const PreviewAnalyticSurface& surface : mState->Extraction.Scene.AnalyticSurfaces)
        {
            if (surface.SourceId == report.SceneDiagnostics.ErrorSourceId)
            {
                return surface.Name.isEmpty() == true ? surface.Id : surface.Name;
            }
        }
        return {};
    }
    if (report.SceneDiagnostics.FieldError != renderer::BoundedFieldError::None)
    {
        for (const PreviewField& field : mState->Extraction.Scene.DistanceFields)
        {
            if (field.Instance.SourceId == report.SceneDiagnostics.ErrorSourceId)
            {
                return field.Name.isEmpty() == true ? field.Id : field.Name;
            }
        }
        return {};
    }
    const uint64 sourceId = report.UnsupportedTransparent != 0 ? report.TransparentSourceId : report.UniformSetSourceId;
    // Items carry SourceId = object index + 1 (see the extraction's item construction).
    const QVector<PreviewObject>& objects = mState->Extraction.Scene.Objects;
    if (sourceId == 0 || sourceId > static_cast<uint64>(objects.size()))
    {
        return {};
    }
    const PreviewObject& object = objects[static_cast<qsizetype>(sourceId - 1)];
    return object.Name.isEmpty() == true ? object.Id : object.Name;
}
const QString& RenderGraphPreview::GetLoadProblem() const noexcept
{
    return mState->LoadProblem;
}
bool RenderGraphPreview::HasFailedDevice() const noexcept
{
    const rhi::StartupState startup = rhi::GetStartup().State;
    return mState->IsAttached == true &&
           (startup == rhi::StartupState::Failed || startup == rhi::StartupState::DeviceLost);
}
bool RenderGraphPreview::HasReadableRasterFallback() const
{
    const QFileInfo fallback(mState->RasterFallbackPath);
    return fallback.isFile() == true && fallback.isReadable() == true;
}
const QString& RenderGraphPreview::GetOutputTarget() const noexcept
{
    return mState->OutputName;
}
bool RenderGraphPreview::CanAdjustRasterExposure() const noexcept
{
    return mState->Active.HasRasterExposure == true && mState->IsFrozen == false;
}
float32 RenderGraphPreview::GetRasterToneMappingExposure() const noexcept
{
    return mState->Active.RasterToneMappingExposure;
}
renderer::ToneCurve RenderGraphPreview::GetRasterToneCurve() const noexcept
{
    return mState->Active.RasterToneCurve;
}
bool RenderGraphPreview::CanShowLightingViews() const noexcept
{
    return mState->Active.HasLightingViews == true && mState->IsFrozen == false;
}
bool RenderGraphPreview::CanShowDefaultRasterLighting() const noexcept
{
    return mState->Active.HasDefaultRasterLighting == true && mState->IsFrozen == false;
}
void RenderGraphPreview::SetWorkLightEnabled(bool isEnabled)
{
    if (mState->IsWorkLightEnabled != isEnabled)
    {
        mState->IsWorkLightEnabled = isEnabled;
        Q_EMIT Changed();
    }
}
void RenderGraphPreview::SetClearGlassEnabled(bool isEnabled)
{
    if (mState->IsClearGlassEnabled != isEnabled)
    {
        mState->IsClearGlassEnabled = isEnabled;
        if (isEnabled == true)
        {
            mState->IsDynamicGiEnabled = false;
        }
        Q_EMIT Changed();
    }
}
void RenderGraphPreview::SetScreenSpaceGiEnabled(bool isEnabled)
{
    if (mState->IsScreenSpaceGiEnabled != isEnabled)
    {
        mState->IsScreenSpaceGiEnabled = isEnabled;
        if (isEnabled == true)
        {
            mState->IsDynamicGiEnabled = false;
        }
        Q_EMIT Changed();
    }
}
void RenderGraphPreview::SetDynamicGiEnabled(bool isEnabled)
{
    if (mState->IsDynamicGiEnabled != isEnabled)
    {
        mState->IsDynamicGiEnabled = isEnabled;
        if (isEnabled == true)
        {
            mState->IsScreenSpaceGiEnabled = false;
            mState->IsClearGlassEnabled = false;
        }
        Q_EMIT Changed();
    }
}
bool RenderGraphPreview::IsDynamicGiEnabled() const noexcept
{
    return mState->IsDynamicGiEnabled;
}
bool RenderGraphPreview::IsScreenSpaceGiEnabled() const noexcept
{
    return mState->IsScreenSpaceGiEnabled;
}
bool RenderGraphPreview::IsClearGlassEnabled() const noexcept
{
    return mState->IsClearGlassEnabled;
}
bool RenderGraphPreview::IsWorkLightEnabled() const noexcept
{
    return mState->IsWorkLightEnabled;
}
bool RenderGraphPreview::CanShowWorkLight() const noexcept
{
    const State& state = *mState;
    return CanShowDefaultRasterLighting() == true && state.OutputName.isEmpty() == true;
}
bool RenderGraphPreview::ShouldShowWorkLight() const noexcept
{
    return mState->IsWorkLightEnabled == true && CanShowWorkLight() == true;
}
QVector<renderer::DirectLight> RenderGraphPreview::GetExtractionLights() const
{
    return mState->Extraction.Lights;
}
bool RenderGraphPreview::FindActiveCaptureProblem(uint32 resource,
                                                  renderer::RenderGraphCaptureProblem& outProblem) const noexcept
{
    const State& state = *mState;
    if (state.Active.Serial == 0 || state.Active.PackagePath != state.RequestedPath)
    {
        return false;
    }
    const uint32 output = resource == format::ABSENT ? state.Active.Resource : resource;
    if (output >= state.Active.CaptureProblems.GetSize())
    {
        return false;
    }
    outProblem = state.Active.CaptureProblems[output];
    return true;
}
bool RenderGraphPreview::IsCopyingOutput() const noexcept
{
    return mState->Reader.IsBusy() == true || mState->IsCopyingDisplay == true;
}
void RenderGraphPreview::SetExtraction(const RenderGraphExtraction& extraction)
{
    State& state = *mState;
    if (state.IsFrozen == true || state.HasStepRequest == true)
    {
        // The live graph keeps the frozen inputs; the edit applies when inspection ends.
        state.PendingExtraction = extraction;
        state.HasPendingExtraction = true;
        state.LiveView = extraction.View;
        state.LiveRevision = extraction.Revision;
        if (state.IsFrozen == true)
        {
            markRayPathStale(QStringLiteral("The World changed after this capture; capture again to trace the edit."));
        }
        return;
    }
    state.Extraction = extraction;
    state.HasExtraction = extraction.Revision != 0;
}

void RenderGraphPreview::SetCamera(const renderer::ViewDescription& view, uint64 revision)
{
    State& state = *mState;
    if (state.IsFrozen == true || state.HasStepRequest == true)
    {
        // Navigation explores the frozen paths; it never moves the frozen graph camera.
        state.LiveView = view;
        state.LiveRevision = revision;
        return;
    }
    state.Extraction.View = view;
    state.Extraction.Revision = revision;
}
void RenderGraphPreview::SetWorldData(const QVector<WorldDataRecordSet>& records, bool hasFailedReplacement)
{
    State& state = *mState;
    if (state.IsFrozen == true || state.HasStepRequest == true)
    {
        // The live graph keeps the frozen World with its records.
        state.PendingWorldData = records;
        state.HasPendingFailedWorldData = hasFailedReplacement;
        state.HasPendingWorldData = true;
        return;
    }
    state.HasFailedWorldData = hasFailedReplacement;
    state.WorldData.SetRecords(records);
    const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
    if (report.Candidate == renderer::RenderGraphCandidateState::Failed &&
        report.CandidateFailureStage == renderer::RenderGraphFailureStage::ExternalInputs &&
        state.RequestedPath.isEmpty() == false)
    {
        // The replacement was refused for its records alone, so new ones can make it drawable without another build.
        static_cast<void>(Load(state.RequestedPath, state.RasterFallbackPath, state.RequestedSource));
    }
}

WorldDataRenderState RenderGraphPreview::GetWorldDataState(const QString& input) const
{
    return mState->WorldData.GetState(input);
}

void RenderGraphPreview::SetPassValues(const QVector<RenderGraphPassValue>& values)
{
    mState->PassValues = values;
    mState->ArePassValuesDirty = true;
}

const QStringList& RenderGraphPreview::GetRefusedPassValues() const noexcept
{
    return mState->RefusedPassValues;
}

void RenderGraphPreview::applyPassValues()
{
    State& state = *mState;
    renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    if (state.ArePassValuesDirty == false || activeOrNull == nullptr)
    {
        return;
    }
    state.ArePassValuesDirty = false;
    state.RefusedPassValues.clear();
    for (const int32 pass : state.ValuedPasses)
    {
        static_cast<void>(activeOrNull->SetPassInputs(static_cast<uint32>(pass), {}));
    }
    state.ValuedPasses.clear();
    for (const RenderGraphPassValue& value : state.PassValues)
    {
        const int32 pass = FindPlanPass(state.Active.Catalogue, value.Pass);
        if (pass < 0 ||
            activeOrNull->SetPassInputs(static_cast<uint32>(pass), value.Inputs) != rhi::RasterStatus::Ready)
        {
            state.RefusedPassValues.append(value.Pass);
            continue;
        }
        state.ValuedPasses.append(pass);
    }
}

bool RenderGraphPreview::RequestResults(uint64 request, const QJsonArray& ports, QString& outProblem)
{
    State& state = *mState;
    const renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    if (state.IsAttached == false || activeOrNull == nullptr || state.Completed.Serial == 0)
    {
        outProblem = QStringLiteral("The preview has not completed a frame yet. Run again after it draws.");
        return false;
    }
    return state.Results
        .Request(state.Device, *activeOrNull, state.Active.Catalogue, state.Completed, request, ports, outProblem);
}

void RenderGraphPreview::CancelResults(uint64 request)
{
    mState->Results.Cancel(request);
}

RenderGraphDetectorRequest RenderGraphPreview::RequestDetector(const QByteArray& sceneIdentity, QString& outProblem)
{
    State& state = *mState;
    const renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    if (state.IsAttached == false || activeOrNull == nullptr || state.Completed.Serial == 0 ||
        state.Extraction.Scene.Identity != sceneIdentity || state.Extraction.Revision != state.Completed.Revision ||
        state.DetectorCells.IsBusy() == true)
    {
        return RenderGraphDetectorRequest::Waiting;
    }
    // Detector records are one buffer of the most cells a detector has; decoding checks each record's revision.
    constexpr usize DETECTOR_BYTES = usize{LUDUS_DETECTOR_MAX_CELLS} * LUDUS_DETECTOR_CELL_BYTES;
    static_assert(DETECTOR_BYTES <= GraphBufferReader::MAX_SLICES * GraphBufferReader::SLICE_BYTES);
    for (const RenderGraphTarget& target : state.Active.Catalogue.Targets)
    {
        rhi::BufferHandle buffer;
        usize byteCount = 0;
        if (target.IsBuffer == false ||
            activeOrNull->GetPersistentBuffer(target.Resource, buffer, byteCount) != rhi::RasterStatus::Ready ||
            byteCount != DETECTOR_BYTES)
        {
            continue;
        }
        const rhi::RasterStatus status = state.DetectorCells.Request(state.Device, buffer, DETECTOR_BYTES);
        if (status == rhi::RasterStatus::Pending)
        {
            return RenderGraphDetectorRequest::Ordered;
        }
        if (status == rhi::RasterStatus::CapacityExceeded || status == rhi::RasterStatus::NotReady)
        {
            return RenderGraphDetectorRequest::Waiting;
        }
        outProblem = QStringLiteral("this device cannot copy the detector's cells (%1). Use the CPU reference.")
                         .arg(DescribeRasterStatus(status));
        return RenderGraphDetectorRequest::Unavailable;
    }
    outProblem = QStringLiteral("the drawing graph has no virtual detector buffer. Create the Virtual detector graph "
                                "and build it to compare.");
    return RenderGraphDetectorRequest::Unavailable;
}

void RenderGraphPreview::serviceResults()
{
    RenderGraphResultValues values;
    while (mState->Results.Poll(values) == true)
    {
        Q_EMIT ResultsRead(values);
    }
    if (mState->DetectorCells.IsBusy() == true)
    {
        QByteArray records;
        if (mState->DetectorCells.Poll(records) != rhi::RasterStatus::Pending)
        {
            Q_EMIT DetectorRead(records);
        }
    }
}

void RenderGraphPreview::dropResults()
{
    mState->Results.Reset();
    mState->DetectorCells.Reset();
    mState->Completed = {};
    Q_EMIT ResultsDropped();
}

void RenderGraphPreview::SetReferenceSize(const QSize& size)
{
    State& state = *mState;
    state.CanFitViewport = false;
    if (state.IsFrozen == true && size != state.Freeze.ReferenceSize)
    {
        markRayPathStale(QStringLiteral("The viewport was resized after this capture; capture again at the new size."));
    }
    state.ReferenceSize = size;
}

void RenderGraphPreview::SetViewportSize(const QSize& drawable)
{
    State& state = *mState;
    state.CanFitViewport = true;
    state.ReferenceSize = drawable;
    if (state.IsFrozen == true && state.GetReference(state.Active) != state.Freeze.ReferenceSize)
    {
        markRayPathStale(QStringLiteral("The viewport was resized after this capture; capture again at the new size."));
    }
}

QSize RenderGraphPreview::GetTargetSize() const noexcept
{
    const State& state = *mState;
    if (state.ShouldRetireTarget == true && state.WaitingOrNull.Get() == nullptr)
    {
        return {};
    }
    const State::Target& target = state.GetNextTarget();
    const QSize reference = state.GetReference(target);
    format::Resource resolved{};
    if (reference.isEmpty() == false && renderer::ResolveRenderGraphResource(target.Descriptions[target.Resource],
                                                                             static_cast<uint32>(reference.width()),
                                                                             static_cast<uint32>(reference.height()),
                                                                             resolved) == rhi::RasterStatus::Ready)
    {
        return {static_cast<int32>(resolved.Width), static_cast<int32>(resolved.Height)};
    }
    return {static_cast<int32>(target.Width), static_cast<int32>(target.Height)};
}

const GraphViewportStatistics& RenderGraphPreview::GetStatistics() const noexcept
{
    return mState->Statistics;
}

void RenderGraphPreview::RecordInspectionConversion(float64 workMilliseconds,
                                                    float64 elapsedMilliseconds,
                                                    float64 publicationMilliseconds) noexcept
{
    if (mState->IsAttached == true)
    {
        mState->Statistics.AddInspectionConversion(workMilliseconds, elapsedMilliseconds);
        mState->Statistics.AddCpuWork(publicationMilliseconds);
    }
}
ViewportFrameTrace& RenderGraphPreview::GetFrameTrace() noexcept
{
    return mState->Trace;
}
void RenderGraphPreview::SetDirectPresentation(bool shouldPresentDirectly) noexcept
{
    mState->ShouldPresentDirectly = shouldPresentDirectly;
}
RenderGraphUniformRepair RenderGraphPreview::GetUniformRepair() const
{
    const State& state = *mState;
    const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
    if (report.ActiveGeneration != 0 && state.ActiveItems.Repair.IsAvailable() == true)
    {
        return state.ActiveItems.Repair;
    }
    if (report.Candidate == renderer::RenderGraphCandidateState::Failed &&
        report.CandidateFailureStage == renderer::RenderGraphFailureStage::ItemValues &&
        state.CandidateItems.Repair.IsAvailable() == true)
    {
        RenderGraphUniformRepair repair = state.CandidateItems.Repair;
        repair.ShouldRestage = true;
        return repair;
    }
    return {};
}
bool RenderGraphPreview::WasExtractionRejected(uint64 revision) const noexcept
{
    const State& state = *mState;
    return revision != 0 && state.UpdatedRevision == revision && IsAccepted(state.ExtractionUpdateStatus) == false;
}
bool RenderGraphPreview::HasOpenSubmission() const noexcept
{
    return mState->HasOpenSubmission == true || mState->Display.HasOpenFrame() == true;
}
void RenderGraphPreview::SetPaused(bool isPaused)
{
    State& state = *mState;
    if (state.IsPaused == isPaused)
    {
        return;
    }
    state.IsPaused = isPaused;
    state.FinishStep();
    state.Pixels.Reset();
    state.PixelProblem.clear();
    Q_EMIT DebugChanged();
}
bool RenderGraphPreview::IsPaused() const noexcept
{
    return mState->IsPaused;
}
bool RenderGraphPreview::IsStepping() const noexcept
{
    return mState->IsPaused == true && (mState->HasStepRequest == true || mState->HasFrameInFlight() == true);
}
bool RenderGraphPreview::Step()
{
    State& state = *mState;
    if (state.IsPaused == false || IsStepping() == true)
    {
        return false;
    }
    state.Pixels.Reset();
    state.PixelProblem.clear();
    if (state.IsFrozen == true)
    {
        state.PixelProblem = QStringLiteral("Finish Ray Paths inspection before stepping the World graph.");
    }
    else if (state.IsAttached == false || state.HasExtraction == false || state.ReferenceSize.isEmpty() == true ||
             GetTargetSize().isEmpty() == true)
    {
        state.PixelProblem = QStringLiteral("Open a drawable World and build its graph before stepping.");
    }
    else if (state.LoadProblem.isEmpty() == true)
    {
        state.StepReferenceSize = state.ReferenceSize;
        state.CanFitStep = state.CanFitViewport;
        state.LiveRevision = 0;
        state.HasStepRequest = true;
        state.FailedOutputGeneration = 0;
        state.FailedOutputRevision = 0;
    }
    Q_EMIT DebugChanged();
    return state.HasStepRequest;
}
bool RenderGraphPreview::HasCpuStep() const noexcept
{
    return mState->CpuImage.Frame != 0;
}

void RenderGraphPreview::PresentCpuStep(const CpuGraphImage& image,
                                        const GraphFrameOrigin& origin,
                                        const renderer::ViewDescription& view)
{
    State& state = *mState;
    if (state.IsPaused == false || IsStepping() == true || image.Image.isNull() == true)
    {
        return;
    }
    state.Pixels.Reset();
    state.PixelProblem.clear();
    state.CpuImage = image;
    state.HasGpuFrame = false;
    state.Presented = {image.Frame, origin.Generation, origin.WorldRevision, image.Samples, false};
    mImage = image.Image;
    mPublishedOrigin = origin;
    mPublishedOrigin.Output = image.Output;
    mImageOrigin = mPublishedOrigin;
    mPresentedView = view;
    mHasPresentedView = true;
    mPresentedGeneration = origin.Generation;
    mPresentedRevision = origin.WorldRevision;
    mPresentedSession = 0;
    Q_EMIT FramePresented();
    if (state.ShouldPresentDirectly == true)
    {
        Q_EMIT state.Display.FrameReady();
    }
    Q_EMIT Changed();
}

RenderGraphCompletedRender RenderGraphPreview::GetPresentedRender() const noexcept
{
    return mState->Presented;
}
const renderer::RenderGraph* RenderGraphPreview::GetPresentedGraphOrNull() const noexcept
{
    const State& state = *mState;
    if (HasCpuStep() == true || state.Presented.Serial == 0 || state.Completed.Serial != state.Presented.Serial ||
        state.Activation.GetReport().ActiveGeneration != state.Presented.Generation)
    {
        return nullptr;
    }
    return mState->Activation.GetActiveOrNull();
}
void RenderGraphPreview::InspectPixel(QPointF position)
{
    State& state = *mState;
    if (state.IsPaused == false)
    {
        return;
    }
    state.Pixels.Reset();
    state.PixelProblem.clear();
    if (HasCpuStep() == true)
    {
        state.PixelProblem = state.CpuImage.DescribePixel(position);
        Q_EMIT DebugChanged();
        return;
    }
    if (IsStepping() == true || HasPresentedCatalogue() == false || state.Completed.Serial == 0 ||
        state.Completed.Serial != state.Presented.Serial)
    {
        state.PixelProblem = QStringLiteral("Wait for a complete step, then click the displayed image again.");
    }
    else
    {
        state.Pixels.Begin(position);
    }
    Q_EMIT DebugChanged();
}
bool RenderGraphPreview::IsReadingPixel() const noexcept
{
    return mState->Pixels.IsBusy();
}
QString RenderGraphPreview::GetPixelReport() const
{
    return mState->PixelProblem.isEmpty() == true ? mState->Pixels.GetReport() : mState->PixelProblem;
}

bool RenderGraphPreview::HasPendingWork() const noexcept
{
    const State& state = *mState;
    const renderer::RenderGraphCandidateState candidate = state.Activation.GetReport().Candidate;
    const bool canPrepare = state.IsPaused == false || state.HasStepRequest == true || state.IsFrozen == true;
    // The next Tick selects the renderer again, or stages the package that Load decoded while the device was busy.
    const bool hasUnstagedRequest =
        state.IsAttached == true && (state.ShouldReselectRenderer == true ||
                                     (state.WaitingOrNull.Get() != nullptr &&
                                      (state.HasStepRequest == true || state.ReferenceSize.isEmpty() == false)));
    return state.ShouldRetireTarget == true || state.HasFrameInFlight() == true || state.Inspector.IsBusy() == true ||
           state.Pixels.IsBusy() == true || state.Display.HasPendingSelectionOutline() == true ||
           state.Capture.HasPendingWork() == true || state.Results.IsBusy() == true ||
           state.DetectorCells.IsBusy() == true ||
           (canPrepare == true &&
            (hasUnstagedRequest == true || state.HasPendingPreparation == true ||
             (state.IsAttached == true && state.IsFrozen == false && state.HasFailedWorldData == false &&
              (state.WorldData.HasPendingWork() == true || state.IsAwaitingWorldData() == true)) ||
             (state.CanSubmitFrames == true && state.IsFrozen == false && state.IsResizeRejected == false &&
              state.HasMismatchedWorldData == false && HasPendingShadowMaps() == true) ||
             candidate == renderer::RenderGraphCandidateState::Preparing ||
             (candidate == renderer::RenderGraphCandidateState::NeedsUpdate && state.HasExtraction == true)));
}
bool RenderGraphPreview::HasPendingShadowMaps() const noexcept
{
    const State& state = *mState;
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    return activeOrNull != nullptr && activeOrNull->HasPendingShadowMaps() == true &&
           state.HasFailedOutput(state.Activation.GetReport().ActiveGeneration,
                                 activeOrNull->GetDrawableSceneRevision()) == false;
}
bool RenderGraphPreview::HasGpuFrame() const noexcept
{
    return mState->HasGpuFrame;
}
GraphDisplayFrames& RenderGraphPreview::GetDisplayFrames() noexcept
{
    return mState->Display;
}
const WorldLightingFrame& RenderGraphPreview::GetPublishedLighting() const noexcept
{
    return mState->PublishedLighting;
}

void RenderGraphPreview::Tick(float64 preparationMilliseconds, RenderGraphPreviewWork work)
{
    State& state = *mState;
    renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    const bool hasPendingSamples = activeOrNull != nullptr && activeOrNull->HasPendingSamples() == true;
    const bool hasActiveWork =
        state.IsAttached == true &&
        ((work == RenderGraphPreviewWork::Render && hasPendingSamples == true) || state.HasOpenSubmission == true ||
         state.IsCopyingDisplay == true || state.Reader.IsBusy() == true || state.IsAwaitingProducer == true ||
         state.Inspector.IsBusy() == true || state.IsInspectionRequested == true || state.Candidate.Serial != 0 ||
         (state.HasExtraction == true &&
          (state.Extraction.Revision != mPresentedRevision || state.Session != mPresentedSession)));
    QElapsedTimer timer;
    timer.start();
    state.CanSubmitFrames = work == RenderGraphPreviewWork::Render;
    state.HasCompletedStatisticsFrame = false;
    // An open graph frame belongs to the graph, which closes it in tick() before other device work.
    if (state.IsAttached == true && state.HasOpenSubmission == false)
    {
        // Moves the selection outline over the shown image without waiting for a new graph frame.
        static_cast<void>(state.Display.PollSelectionOutline());
    }
    const bool wasStepping = IsStepping();
    tick(work);
    if (wasStepping == true && IsStepping() == false)
    {
        Q_EMIT DebugChanged();
    }
    if (state.IsAttached == false)
    {
        return;
    }
    if (work == RenderGraphPreviewWork::Render || state.IsFailureRequested == true)
    {
        pollFailures();
    }
    if (hasActiveWork == true || state.HasCompletedStatisticsFrame == true)
    {
        state.Statistics.AddCpuWork(preparationMilliseconds +
                                    static_cast<float64>(timer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND);
    }
    if (state.HasCompletedStatisticsFrame == true)
    {
        state.Statistics.CompleteFrame(time::Now().Nanoseconds,
                                       state.HasGpuFrame == true
                                           ? 0
                                           : static_cast<float64>(state.ReadbackTimer.nsecsElapsed()) /
                                                 NANOSECONDS_PER_MILLISECOND);
        Q_EMIT FramePresented();
        if (state.ShouldPresentDirectly == true)
        {
            Q_EMIT state.Display.FrameReady();
        }
    }
    if (state.HasSlowFrames == true)
    {
        state.HasSlowFrames = false;
        Q_EMIT SlowFramesDetected(state.SlowFrames.GetStreakMilliseconds());
    }
}
void RenderGraphPreview::tick(RenderGraphPreviewWork work)
{
    LUDUS_PROFILE_SCOPE(EditorRenderGraphTick);
    State& state = *mState;
    if (state.IsAttached == false)
    {
        return;
    }
    if (state.Display.HasOpenFrame() == true)
    {
        // Its owner closes the frame before other device work. PollSelectionOutline has already retried a
        // recomposition in this Tick; a graph copy's composition is retried with the copy.
        if (state.IsCopyingDisplay == true)
        {
            finishDisplayCopy();
        }
        return;
    }
    serviceResults();
    if (state.HasOpenSubmission == true)
    {
        renderer::RenderGraph* active = state.Activation.GetActiveOrNull();
        LUDUS_REQUIRE(active != nullptr);
        submitFrame(*active, state.OpenSubmissionGeneration, state.OpenSubmissionRevision);
        return;
    }
    if (state.Inspector.IsBusy() == true)
    {
        const QElapsedTimer inspectionTimer = state.InspectionTimer;
        QElapsedTimer inspectionCpuTimer;
        inspectionCpuTimer.start();
        finishInspection();
        if (state.IsAttached == false)
        {
            return;
        }
        state.InspectionCpuMilliseconds +=
            static_cast<float64>(inspectionCpuTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
        if (state.Inspector.IsBusy() == false)
        {
            state.Statistics.AddInspection(state.InspectionCpuMilliseconds,
                                           static_cast<float64>(inspectionTimer.nsecsElapsed()) /
                                               NANOSECONDS_PER_MILLISECOND);
        }
        if (state.Inspector.IsSourcePending() == true)
        {
            return;
        }
    }
    if (state.IsCopyingDisplay == true)
    {
        finishDisplayCopy();
        return;
    }
    if (state.Reader.IsBusy() == true)
    {
        finishCopy();
        return;
    }
    if (state.IsAwaitingProducer == true)
    {
        renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect = rhi::TextureAspect::Color;
        uint32 resource = state.Active.Resource;
        uint32 width = state.Active.Width;
        uint32 height = state.Active.Height;
        if (state.OutputName.isEmpty() == false)
        {
            const qsizetype index = state.Active.Catalogue.Find(state.OutputName);
            if (index < 0)
            {
                state.IsAwaitingProducer = false;
                state.FailedOutputGeneration = state.RenderedGeneration;
                state.FailedOutputRevision = state.RenderedRevision;
                state.Trace.Cancel("selected output unavailable");
                setStatus(QStringLiteral("The selected graph target is unavailable; the shown frame is kept."));
                return;
            }
            const RenderGraphTarget& target = state.Active.Catalogue.Targets[index];
            resource = target.Resource;
            width = target.Width;
            height = target.Height;
        }
        const rhi::RasterStatus exported = activeOrNull == nullptr
                                               ? rhi::RasterStatus::InvalidState
                                               : activeOrNull->GetResourceAllocation(resource, texture, aspect);
        if (exported == rhi::RasterStatus::NotReady &&
            state.ProducerTimer.elapsed() < state.ProducerTimeoutMilliseconds)
        {
            return;
        }
        if (exported != rhi::RasterStatus::Ready)
        {
            state.IsAwaitingProducer = false;
            state.Trace.Cancel("producer failed");
            setStatus(QStringLiteral("The preview frame did not complete (%1); the shown frame is kept.")
                          .arg(DescribeRasterStatus(exported)));
            return;
        }
        if (state.ShouldRetireTarget == true)
        {
            state.IsAwaitingProducer = false;
            state.Trace.Cancel("target changed");
            return;
        }
        // The selected output may have changed while the producer was pending. Keep the route of
        // the exact texture being copied. A later output revision discards this copy before publication.
        state.LightingSource = activeOrNull->GetDrawableLightingSource(resource);
        // Retrying a busy display slot still refers to the same completed submission.
        if (state.Completed.Serial == 0)
        {
            ++state.CompletedSerial;
            state.Completed =
            {
                .Serial = state.CompletedSerial,
                .Generation = state.RenderedGeneration,
                .Revision = state.RenderedRevision,
                .Samples = activeOrNull->GetSubmittedRaySamples(),
                .IsAccumulationComplete =
                    activeOrNull->HasPendingSamples() == false && activeOrNull->HasPendingShadowMaps() == false,
            };
        }
        format::Resource description;
        const bool canUseGpuDisplay = state.ShouldPresentDirectly == true && aspect == rhi::TextureAspect::Color &&
                                      activeOrNull->GetResourceDescription(resource, description) == true &&
                                      description.IsExported != 0;
        // Transient attachments remain owned by their graph pool and cannot be imported into
        // the display-copy graph. Explicit inspection keeps the existing readback path.
        if (canUseGpuDisplay == true)
        {
            const rhi::RasterStatus copied =
                state.Display.Copy(state.Surface,
                                   texture,
                                   width,
                                   height,
                                   state.HasRenderedView == true ? &state.RenderedView.WorldToClip : nullptr);
            if (copied == rhi::RasterStatus::NotReady)
            {
                state.Trace.SetStage("Await GPU display capacity");
                return;
            }
            state.IsAwaitingProducer = false;
            state.ReadingOutputRevision = state.OutputRevision;
            if (copied == rhi::RasterStatus::Ready)
            {
                publishFrame(true);
            }
            else if (copied == rhi::RasterStatus::Pending)
            {
                state.IsCopyingDisplay = true;
                state.Trace.SetStage("Await GPU display snapshot");
            }
            else
            {
                state.FailedOutputGeneration = state.RenderedGeneration;
                state.FailedOutputRevision = state.RenderedRevision;
                state.Trace.Cancel("GPU display copy failed");
                setStatus(QStringLiteral("GPU presentation failed (%1); the shown frame is kept.")
                              .arg(DescribeRasterStatus(copied)));
            }
            return;
        }
        state.IsAwaitingProducer = false;
        state.ReadingOutputRevision = state.OutputRevision;
        state.Trace.SetStage("Readback requests and wait (observed)");
        state.ReadbackTimer.start();
        const RenderTargetReadStatus started =
            state.Reader.Begin(state.Device, state.Surface, texture, aspect, width, height);
        if (started != RenderTargetReadStatus::Pending && started != RenderTargetReadStatus::Complete)
        {
            state.FailedOutputGeneration = state.RenderedGeneration;
            state.FailedOutputRevision = state.RenderedRevision;
            state.Trace.Cancel("readback request rejected");
            setStatus(
                started == RenderTargetReadStatus::Undefined
                    ? QStringLiteral("The selected graph target was discarded or has undefined contents; "
                                     "the shown frame is kept.")
                    : QStringLiteral("The preview frame cannot be copied on this device; the shown frame is kept."));
            return;
        }
        finishCopy();
        return;
    }
    if (state.ShouldRetireTarget == true)
    {
        // Producer, export copies and inspection reads have drained. Display slots have their own
        // consumer leases and stay visible. A fresh activation cannot inherit temporal history or
        // send the incoming extraction to the outgoing graph, even for identical package bytes.
        state.Inspector.Release();
        dropResults();
        state.ValuedPasses.clear();
        state.WorldData.Release();
        state.Activation.Reset();
        state.Active = {};
        state.Candidate = {};
        state.HasPendingPreparation = false;
        state.AppliedReference = {};
        if (initializeActivation(state.Device) == false)
        {
            return;
        }
        state.ShouldRetireTarget = false;
    }
    if (work == RenderGraphPreviewWork::FinishPending)
    {
        state.Trace.Cancel("capture owns viewport device");
        return;
    }
    // No frame is open and no export copy is in flight: the active graph's attachments hold
    // the last completed frame until the next Render, so scripts and the viewer read them now.
    if (state.Completed.Serial != 0)
    {
        Q_EMIT ResultsReadable(state.Completed);
    }
    if (state.IsInspectionEnabled == true && state.IsInspectionRequested == true && state.Inspector.IsBusy() == false &&
        beginInspection() == true)
    {
        return;
    }
    if (state.Pixels.IsBusy() == true)
    {
        const renderer::RenderGraph* graphOrNull = state.Activation.GetActiveOrNull();
        if (graphOrNull == nullptr || state.Completed.Serial != state.Presented.Serial)
        {
            state.Pixels.Reset();
            state.PixelProblem = QStringLiteral("The graph changed. Step it and pick the pixel again.");
        }
        else
        {
            state.Pixels.Poll(state.Device, state.Surface, *graphOrNull, state.Active.Catalogue);
        }
        if (state.Pixels.IsBusy() == false)
        {
            Q_EMIT DebugChanged();
        }
        return;
    }
    // Keep the producer allocations as well as the display snapshot while idle. A resize or
    // activation could otherwise retire the textures underneath a click on the paused image.
    if (state.IsPaused == true && state.HasStepRequest == false && state.IsFrozen == false)
    {
        return;
    }
    if (state.ShouldReselectRenderer == true)
    {
        static_cast<void>(Load(state.RequestedPath, state.RasterFallbackPath, state.RequestedSource));
    }
    else if (state.WaitingOrNull.Get() != nullptr &&
             (state.HasStepRequest == true || state.ReferenceSize.isEmpty() == false))
    {
        static_cast<void>(stage());
    }
    advance(state.HasStepRequest == true || (work == RenderGraphPreviewWork::Render && state.IsPaused == false));
    if (state.HasStepRequest == true)
    {
        const renderer::RenderGraphCandidateState candidate = state.Activation.GetReport().Candidate;
        if (candidate == renderer::RenderGraphCandidateState::Failed ||
            candidate == renderer::RenderGraphCandidateState::RestartRequired || state.IsResizeRejected == true ||
            state.LoadProblem.isEmpty() == false || state.IsFrozen == true ||
            (state.UpdatedRevision == state.Extraction.Revision && IsAccepted(state.ExtractionUpdateStatus) == false))
        {
            state.FinishStep();
        }
    }
}

void RenderGraphPreview::finishCopy()
{
    State& state = *mState;
    const RenderTargetReadStatus status = state.Reader.Poll();
    if (status != RenderTargetReadStatus::Pending && state.ReadingOutputRevision != state.OutputRevision)
    {
        // A superseded read cannot consume the new selection's pending publication marker.
        state.Reader.Cancel();
        state.Trace.Cancel("output selection superseded");
        return;
    }
    if (status == RenderTargetReadStatus::Complete)
    {
        state.Trace.SetStage("CPU display image conversion");
        InspectedTexture texture = state.Reader.TakeTexture();
        TextureDisplaySettings settings;
        if (texture.Encoding == TexelEncoding::Depth32Float)
        {
            settings.Range = TextureRangeMode::Automatic;
        }
        TextureValueRange range;
        {
            LUDUS_PROFILE_SCOPE(EditorGraphDisplayImageConversion);
            mImage = MakeDisplayImage(texture, settings, range);
        }
        mOutputTexture = Move(texture);
        publishFrame();
    }
    else if (status == RenderTargetReadStatus::Failed || status == RenderTargetReadStatus::Undefined)
    {
        state.Reader.Cancel();
        state.Trace.Cancel("output readback failed");
        setStatus(QStringLiteral("The preview frame copy failed; the shown frame is kept."));
    }
}

const GraphFrameOrigin& RenderGraphPreview::GetPublishedOrigin() const noexcept
{
    return mPublishedOrigin;
}

const GraphFrameOrigin& RenderGraphPreview::GetImageOrigin() const noexcept
{
    return mImageOrigin;
}

void RenderGraphPreview::publishFrame(bool isGpuFrame)
{
    State& state = *mState;
    state.CpuImage = {};
    state.Presented = state.Completed;
    state.HasGpuFrame = isGpuFrame;
    state.PublishedLighting = state.DescribeOutputLighting();
    if (isGpuFrame == true)
    {
        state.Display.PublishCopy(state.PublishedLighting);
    }
    state.Trace.Publish();
    const RenderGraphPreviewSource& source = state.Active.Source;
    mPublishedOrigin =
    {
        .Generation = state.RenderedGeneration,
        .WorldRevision = state.RenderedRevision,
        .SourceRevision = source.SourceRevision,
        .Graph = source.RootFile.isEmpty() == false ? source.RootFile : state.Active.OriginName,
        .Configuration = source.Configuration,
        .Output = state.OutputName.isEmpty() == true ? QStringLiteral("Final") : state.OutputName,
        .InputIdentity = source.InputIdentity,
        .TargetChoice = state.Active.IsDiagnostic == true && state.TargetChoice.isEmpty() == false
                            ? state.TargetChoice + QStringLiteral(" (Force raster diagnostic)")
                            : state.TargetChoice,
        .ProjectGraphPath = source.ProjectGraphPath,
        .LightingSource = state.LightingSource,
    };
    if (isGpuFrame == false)
    {
        mImageOrigin = mPublishedOrigin;
    }
    mPresentedGeneration = state.RenderedGeneration;
    mPresentedRevision = state.RenderedRevision;
    state.WorldData.Present(mPresentedRevision);
    mPresentedView = state.RenderedView;
    mHasPresentedView = state.HasRenderedView;
    mPresentedSession = state.Session;
    QString status = mPresentedRevision == state.MaterialStatusRevision ? state.MaterialStatus : QString{};
    const renderer::RenderGraph* graphOrNull = state.Activation.GetActiveOrNull();
    if (graphOrNull != nullptr && graphOrNull->GetReport().SceneRevision == mPresentedRevision &&
        graphOrNull->GetReport().HasUnrenderedRasterWater == true)
    {
        if (status.isEmpty() == false)
        {
            status += QLatin1Char(' ');
        }
        status +=
            QStringLiteral("Procedural Water uses its assigned material in this view. To preview water, choose the "
                           "Default raster graph with Final output on Metal or Vulkan and turn off Atmosphere and "
                           "skin diffusion.");
    }
    mPresentedIndirectDiffuseStatus.clear();
    if (state.OutputName.isEmpty() == true && state.HasRenderedView == true &&
        state.RenderedView.LightingView == renderer::DeferredLightingView::IndirectDiffuse)
    {
        if (state.RenderedView.DiffuseBounce == renderer::ScreenSpaceDiffuse::DynamicProbes)
        {
            mPresentedIndirectDiffuseStatus =
                state.HasRenderedDynamicDiffuse == true
                    ? QStringLiteral("DDGI is active. Showing one diffuse bounce from world-space probes.")
                    : QStringLiteral("DDGI unavailable. Use Metal or Vulkan with inline ray queries and opaque "
                                     "geometry in the default raster graph with Atmosphere and skin diffusion off.");
        }
        else if (state.RenderedView.DiffuseBounce == renderer::ScreenSpaceDiffuse::Off)
        {
            mPresentedIndirectDiffuseStatus =
                QStringLiteral("Screen-space GI is off. Enable Screen-space GI (trial) in the display controls.");
        }
        else if (state.HasRenderedScreenSpaceDiffuse == false)
        {
            mPresentedIndirectDiffuseStatus =
                QStringLiteral("Screen-space GI is unavailable in this view. Use Metal or Vulkan with visible "
                               "opaque geometry, and turn off baked GI, Atmosphere, skin diffusion, and trial "
                               "glass refraction.");
        }
        else
        {
            mPresentedIndirectDiffuseStatus =
                QStringLiteral("Screen-space diffuse GI is active. Black shows zero bounce.");
        }
    }
    if (state.OutputName.isEmpty() == true && state.HasRenderedView == true &&
        state.RenderedView.LightingView == renderer::DeferredLightingView::Final &&
        state.RenderedView.DiffuseBounce == renderer::ScreenSpaceDiffuse::DynamicProbes &&
        state.HasRenderedDynamicDiffuse == false)
    {
        status += QStringLiteral(" DDGI unavailable. Use Metal or Vulkan with inline ray queries and opaque geometry "
                                 "with Atmosphere and skin diffusion off.");
    }
    setStatus(status);
    state.IsInspectionRequested = state.IsInspectionEnabled == true && state.InspectedName.isEmpty() == false;
    state.HasCompletedStatisticsFrame = true;
    if (state.FrameTimer.isValid() == true)
    {
        const float64 frameMilliseconds =
            static_cast<float64>(state.FrameTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
        state.FrameTimer.invalidate();
        if (state.SlowFrames.AddFrame(state.RenderedGeneration, frameMilliseconds) == true &&
            CanSwitchToRasterFallback() == true && state.SuggestedFallbackPath != state.Active.PackagePath)
        {
            state.HasSlowFrames = true;
        }
    }
}
void RenderGraphPreview::finishDisplayCopy()
{
    State& state = *mState;
    const rhi::RasterStatus status = state.Display.PollCopy();
    if (status == rhi::RasterStatus::Pending)
    {
        return;
    }
    state.IsCopyingDisplay = false;
    if (status == rhi::RasterStatus::Ready && state.ReadingOutputRevision == state.OutputRevision)
    {
        publishFrame(true);
    }
    else
    {
        state.Display.DiscardCopy();
        if (state.ReadingOutputRevision == state.OutputRevision)
        {
            state.FailedOutputGeneration = state.RenderedGeneration;
            state.FailedOutputRevision = state.RenderedRevision;
        }
        state.Trace.Cancel("GPU display copy failed or superseded");
        setStatus(QStringLiteral("GPU presentation was superseded or failed; the shown frame is kept."));
    }
}

void RenderGraphPreview::advance(bool shouldSubmitFrame)
{
    State& state = *mState;
    // A frame's time includes the camera and scene update that precedes its submission.
    QElapsedTimer frameTimer;
    frameTimer.start();
    // No live frame or export copy is in flight here, so the capture graph may submit its sample.
    if (state.Capture.Advance() == true)
    {
        Q_EMIT RayPathCaptureChanged();
    }
    if (state.HasStepRequest == false && state.ReferenceSize.isEmpty() == true)
    {
        return;
    }
    const QSize reference = state.GetReference(state.GetNextTarget());
    // Resize acts on both generations. If the outgoing graph cannot fit the new reference, let the
    // replacement finish at its staged size and apply the resize once it owns the view.
    if (state.AppliedReference != reference &&
        (state.CanFitViewport == false || state.Active.FitReference(reference) == reference))
    {
        const rhi::RasterStatus resized =
            state.Activation.Resize(static_cast<uint32>(reference.width()), static_cast<uint32>(reference.height()));
        state.AppliedReference = reference;
        state.IsResizeRejected = IsAccepted(resized) == false;
        if (IsAccepted(resized) == false)
        {
            setStatus(QStringLiteral("The requested render size was rejected (%1); the shown frame is kept. Reduce the "
                                     "connected RenderSize scale or fixed dimensions, then retry.")
                          .arg(DescribeRasterStatus(resized)));
            return;
        }
        state.UpdatedRevision = 0;
        state.ResolveTarget(state.Candidate);
    }
    if (state.IsResizeRejected == true)
    {
        return;
    }
    const renderer::RenderGraphActivationReport before = state.Activation.GetReport();
    // No export consumer is outstanding here, so Poll may activate and Reset the old generation.
    const rhi::RasterStatus preparation = state.Activation.Poll();
    state.HasPendingPreparation = preparation == rhi::RasterStatus::Pending;
    // The drawing graph refused a large World's ray scene after Update accepted it, while the scene prepared off
    // this thread. Offer the extraction again: Update then reports that refusal at once, which names the repair.
    const renderer::RenderGraph* preparingGraphOrNull = state.Activation.GetActiveOrNull();
    if (IsAccepted(preparation) == false && preparingGraphOrNull != nullptr &&
        preparingGraphOrNull->GetLastFailureStage() == renderer::RenderGraphFailureStage::RayScene)
    {
        state.UpdatedRevision = 0;
    }
    const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
    const bool hasActivated =
        report.ActiveGeneration != before.ActiveGeneration && report.ActiveGeneration == state.Candidate.Serial;
    if (before.IsCandidateSetupReady == false && (report.IsCandidateSetupReady == true || hasActivated == true))
    {
        state.TraceCandidateSetupReady();
    }
    if (hasActivated == true)
    {
        if (state.Active.Source.EditTrace.CandidateId != state.Candidate.Source.EditTrace.CandidateId)
        {
            EndViewportTrace(state.Active.Source.EditTrace.Lifetime, "superseded before paint");
        }
        state.Active = state.Candidate;
        state.Candidate = {};
        state.Completed = {};
        state.ValuedPasses.clear();
        state.ArePassValuesDirty = true;
        EndViewportTrace(state.CandidateActivationTrace, "activated");
        // The activation records only revisions the drawing generation accepted, so a generation replacing one
        // that rejected the retained extraction (Force raster over a graph that rejects the World's alpha-masked
        // materials) activates without it. Offer the extraction again rather than wait for a World edit.
        if (IsAccepted(state.ExtractionUpdateStatus) == false)
        {
            state.UpdatedRevision = 0;
        }
        if (state.IsFrozen == true)
        {
            markRayPathStale(QStringLiteral("The graph was rebuilt after this capture; capture again to trace the "
                                            "new generation."));
        }
        // A rebuilt generation renumbers textures; the selection follows its name.
        Q_EMIT TargetsChanged();
        const uint64 offered = state.Extraction.Revision;
        Q_EMIT GenerationActivated(report.ActiveGeneration);
        state.AwaitedValueRevision =
            state.PassValues.isEmpty() == false && state.Extraction.Revision != offered ? state.Extraction.Revision : 0;
    }
    if (report.Candidate != before.Candidate || report.ActiveGeneration != before.ActiveGeneration)
    {
        Q_EMIT Changed();
    }
    if (const renderer::RenderGraph* activatedOrNull = state.Activation.GetActiveOrNull();
        hasActivated == true && activatedOrNull != nullptr)
    {
        state.WorldData.AcceptUpdate(*activatedOrNull, state.UpdatedRevision);
        state.HasMismatchedWorldData = false;
    }
    // Do not let edits rebind a held capture or pair the next scene with an older record array.
    if (state.IsFrozen == false && state.HasFailedWorldData == false &&
        state.WorldData.Advance(state.Device, state.Activation) == true)
    {
        Q_EMIT WorldDataReady();
    }
    const bool hasCandidateRefused = state.Extraction.Revision == state.UpdatedRevision &&
                                     state.RefusingCandidateSerial != 0 &&
                                     state.RefusingCandidateSerial == state.Candidate.Serial;
    if (state.HasExtraction == true && state.CanDrawExtraction() == true &&
        (state.Extraction.Revision != state.UpdatedRevision ||
         (report.Candidate == renderer::RenderGraphCandidateState::NeedsUpdate && hasCandidateRefused == false)))
    {
        applyPassValues();
        // One editor view feeds every generation camera; the drawing generation sets the count.
        const uint32 cameraCount = report.ActiveGeneration != 0 ? state.Active.Cameras : state.Candidate.Cameras;
        renderer::ViewDescription view = state.Extraction.View;
        if (state.Extraction.HasProceduralWater == true)
        {
            view.ShouldRenderRasterWater = true;
            view.ShouldAllowOpaqueWaterFallback = true;
        }
        QVector<renderer::ViewDescription> cameras(static_cast<qsizetype>(cameraCount), view);
        renderer::RenderGraphReport graphReport;
        renderer::SceneShaderInputs shaderInputs = state.Extraction.ShaderInputs;
        shaderInputs.SurfaceCharts = {state.Extraction.SurfaceCharts.constData(),
                                      static_cast<usize>(state.Extraction.SurfaceCharts.size())};
        if (state.Extraction.SurfaceBake.isNull() == false &&
            state.Extraction.SurfaceBake->Mode != WorldSurfaceBakeMode::BounceOnlyCorners)
        {
            shaderInputs.BakedLightIds = {state.Extraction.Scene.AlwaysOnLightIds.constData(),
                                          static_cast<usize>(state.Extraction.Scene.AlwaysOnLightIds.size())};
        }
        shaderInputs.ProbeReceiverIds = {state.Extraction.ProbeReceiverIds.constData(),
                                         static_cast<usize>(state.Extraction.ProbeReceiverIds.size())};
        shaderInputs.Lights = {state.Extraction.Lights.constData(), static_cast<usize>(state.Extraction.Lights.size())};
        shaderInputs.Luminaires = {state.Extraction.Scene.Luminaires.Luminaires,
                                   state.Extraction.Scene.Luminaires.Count};
        // Each generation reads its own uniform fields, so each receives items packed by name for its layout.
        const renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
        PackGenerationItems(state.Extraction,
                            state.Active.Catalogue,
                            activeOrNull != nullptr
                                ? activeOrNull->GetWorldFeatureSupport(renderer::WorldFeature::Foliage)
                                : renderer::WorldFeatureSupport::NotRendered,
                            state.ActiveItems);
        // A failed replacement keeps the packing that names its missing values for the Add values repair; the
        // activation reads no candidate table then, so the drawing one stands in.
        const bool hasLiveCandidate = report.Candidate == renderer::RenderGraphCandidateState::Preparing ||
                                      report.Candidate == renderer::RenderGraphCandidateState::NeedsUpdate;
        if (hasLiveCandidate == true)
        {
            PackGenerationItems(state.Extraction,
                                state.Candidate.Catalogue,
                                state.Activation.GetCandidateWorldFeatureSupport(renderer::WorldFeature::Foliage),
                                state.CandidateItems);
        }
        const PackedGenerationItems& candidateItems =
            hasLiveCandidate == true ? state.CandidateItems : state.ActiveItems;
        const renderer::RenderGraphGenerationItems generationItems =
        {
            .Active = {state.ActiveItems.Items.constData(), static_cast<usize>(state.ActiveItems.Items.size())},
            .Candidate = {candidateItems.Items.constData(), static_cast<usize>(candidateItems.Items.size())},
        };
        // A diagnostic marker cannot stand in for a missing blended pass during replacement.
        bool hasTransparent = false;
        for (const renderer::RenderGraphItem& item : state.Extraction.Items)
        {
            hasTransparent = hasTransparent == true || item.Coverage == renderer::RenderGraphMaterial::Transparent;
        }
        const rhi::RasterStatus updated = state.Activation.Update(
            {state.Extraction.Meshes.constData(), static_cast<usize>(state.Extraction.Meshes.size())},
            generationItems,
            {cameras.constData(), static_cast<usize>(cameras.size())},
            state.Extraction.Revision,
            hasTransparent == true ? renderer::RenderGraphCoveragePolicy::RejectIncomplete
                                   : renderer::RenderGraphCoveragePolicy::DiagnosticColor,
            graphReport,
            &shaderInputs,
            state.Extraction.ContentRevision);
        state.HasPendingPreparation = state.HasPendingPreparation == true || updated == rhi::RasterStatus::Pending;
        if (IsAccepted(updated) == true)
        {
            state.RecordSubmittedView(state.Extraction, view);
            if (activeOrNull != nullptr)
            {
                state.WorldData.AcceptUpdate(*activeOrNull, state.Extraction.Revision);
                const bool hasChanged = state.Extraction.ContentRevision != state.UpdatedContentRevision;
                state.HasMismatchedWorldData = (hasChanged == true || state.HasMismatchedWorldData == true) &&
                                               state.WorldData.IsRefusedByDrawnGraph() == true;
            }
            state.MaterialStatusRevision = state.Extraction.Revision;
            state.MaterialStatus =
                graphReport.SceneDiagnostics.ErrorBindings == 0
                    ? QString{}
                    : QStringLiteral(
                          "%1 material bindings use the non-emissive error material; first object %2, material %3.")
                          .arg(graphReport.SceneDiagnostics.ErrorBindings)
                          .arg(graphReport.SceneDiagnostics.ErrorSourceId)
                          .arg(graphReport.SceneDiagnostics.ErrorMaterial);
            QString atmosphereStatus = state.Extraction.Scene.AtmosphereStatus;
            const renderer::AtmosphereDescription& atmosphere = state.Extraction.View.Atmosphere;
            const float64 maximumAltitude =
                renderer::GetAtmosphereMaximumViewAltitude(atmosphere, state.Extraction.View.OrthographicCamera);
            float64 altitude = 0;
            // A graph that omits the Atmosphere sky draws none, so its altitude range does not apply.
            if (atmosphere.IsEnabled == true &&
                (graphReport.UnrenderedWorldFeatures &
                 renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky)) == 0 &&
                renderer::TryGetAtmosphereAltitude(atmosphere, state.Extraction.View.CameraPosition, altitude) ==
                    true &&
                (altitude < 0 || altitude > maximumAltitude))
            {
                atmosphereStatus = QStringLiteral("Camera altitude %1 m is outside the supported sky range of 0–%2 m. "
                                                  "Move the camera into range or use a perspective camera for orbit.")
                                       .arg(altitude)
                                       .arg(maximumAltitude);
            }
            if (atmosphereStatus.isEmpty() == false)
            {
                if (state.MaterialStatus.isEmpty() == false)
                {
                    state.MaterialStatus += QLatin1Char(' ');
                }
                state.MaterialStatus += atmosphereStatus;
            }
        }
        // NotReady means no generation could accept it yet (first candidate still preparing): retry.
        if (updated != rhi::RasterStatus::NotReady)
        {
            state.UpdatedRevision = state.Extraction.Revision;
            state.UpdatedContentRevision = state.Extraction.ContentRevision;
            state.UpdatedMembers = State::MakeMembers(state.Extraction);
            state.ExtractionUpdateStatus = updated;
            state.RefusingCandidateSerial =
                IsAccepted(updated) == false && report.ActiveGeneration == 0 ? state.Candidate.Serial : 0;
            // Update reports the drawing generation's result, or the candidate's while none is active.
            const QString& uniformProblem =
                report.ActiveGeneration != 0 ? state.ActiveItems.Problem : state.CandidateItems.Problem;
            if (IsAccepted(updated) == false && uniformProblem.isEmpty() == false)
            {
                setStatus(uniformProblem + QStringLiteral(" The shown frame is kept."));
            }
            else if (IsAccepted(updated) == false)
            {
                const QString modelFailure = DescribeLightTransformerPreparationFailure(graphReport.Model);
                // Update reports the active graph's result, or the candidate's while none is active.
                const renderer::RenderGraph* drawingOrNull = state.Activation.GetActiveOrNull();
                const QString rejection = DescribeRenderGraphSceneRejection(
                    drawingOrNull != nullptr ? drawingOrNull->GetLastRejection()
                                             : state.Activation.GetReport().CandidateRejection,
                    graphReport,
                    GetRejectedObjectName(graphReport));
                if (rejection.isEmpty() == false)
                {
                    setStatus(rejection + QStringLiteral(" The shown frame is kept."));
                }
                else
                {
                    setStatus(modelFailure.isEmpty() == false
                                  ? modelFailure +
                                        QStringLiteral(" The shown frame is kept; repair the inputs and preview again.")
                                  : DescribeRenderGraphExtractionFailure(updated,
                                                                         graphReport.SceneDiagnostics,
                                                                         state.Extraction.ShaderInputs.Materials,
                                                                         GetRejectedObjectName(graphReport)));
                }
            }
            Q_EMIT Changed();
        }
    }
    const renderer::RenderGraphActivationReport modelReport = state.Activation.GetReport();
    if (modelReport.Candidate == renderer::RenderGraphCandidateState::Failed)
    {
        state.FinishCandidateTrace("renderer preparation failed");
        const QString modelFailure = DescribeLightTransformerPreparationFailure(modelReport.CandidateReport.Model);
        if (modelReport.CandidateFailureStage == renderer::RenderGraphFailureStage::ItemValues &&
            state.CandidateItems.Problem.isEmpty() == false)
        {
            // The replacement reads per-draw values that the World does not give every object.
            setStatus(state.CandidateItems.Problem + QStringLiteral(" The shown frame is kept."));
        }
        else if (modelFailure.isEmpty() == false)
        {
            setStatus(modelFailure + QStringLiteral(" The shown frame is kept; repair the inputs and preview again."));
        }
        else if (const QString rejection =
                     DescribeRenderGraphSceneRejection(modelReport.CandidateRejection,
                                                       modelReport.CandidateReport,
                                                       GetRejectedObjectName(modelReport.CandidateReport));
                 rejection.isEmpty() == false)
        {
            // The replacement rejected the World the drawing generation accepts, as when Force raster is turned off
            // over a graph whose depth-only prepass would seal alpha-masked materials.
            setStatus(rejection + QStringLiteral(" The shown frame is kept."));
        }
    }
    renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    if (activeOrNull == nullptr)
    {
        return;
    }
    bool hasResized = false;
    for (RenderGraphTarget& target : state.Active.Catalogue.Targets)
    {
        format::Resource resolved{};
        if (activeOrNull->GetResourceDescription(target.Resource, resolved) == true)
        {
            hasResized = hasResized == true || target.Width != resolved.Width || target.Height != resolved.Height;
            target.Width = resolved.Width;
            target.Height = resolved.Height;
            if (target.Resource == state.Active.Resource)
            {
                state.Active.Width = resolved.Width;
                state.Active.Height = resolved.Height;
            }
        }
    }
    if (hasResized == true)
    {
        mPresentedSession = 0;
        state.FailedOutputGeneration = 0;
        state.FailedOutputRevision = 0;
        Q_EMIT TargetsChanged();
    }
    if (state.IsExecutionPending == true)
    {
        // Between frames: no submission is open here, so only an unready graph defers the change.
        const rhi::RasterStatus selected = state.Activation.SetExecution(state.Execution);
        if (selected != rhi::RasterStatus::InvalidState)
        {
            state.IsExecutionPending = false;
            mPresentedSession = 0;
            if (selected == rhi::RasterStatus::Unsupported)
            {
                setStatus(QStringLiteral("This graph is outside the ordered-graph profile (one offscreen chain of "
                                         "color-and-depth and bilinear upscale passes); it keeps recording "
                                         "directly."));
            }
        }
    }
    if (state.HasMismatchedWorldData == true)
    {
        // The last complete image stays until the replacement draws this World with its records.
        return;
    }
    const uint64 drawable = activeOrNull->GetDrawableSceneRevision();
    // While frozen the inspection view is rasterized from the free camera; the live graph waits.
    if (shouldSubmitFrame == false)
    {
        state.Trace.Cancel("viewport output hidden");
        return;
    }
    if (state.AwaitedValueRevision != 0)
    {
        // The shown frame stays until the new generation draws with the live values. A failed update draws without.
        const bool isPending = state.HasPendingPreparation == true && IsAccepted(state.ExtractionUpdateStatus) == true;
        if (drawable < state.AwaitedValueRevision && isPending == true && state.IsFrozen == false)
        {
            return;
        }
        state.AwaitedValueRevision = 0;
    }
    // A replacement may prepare alongside a still-drawable old graph. Never spend a step
    // on that graph or on the previous camera while the requested revision prepares.
    if (state.HasStepRequest == true && (modelReport.Candidate != renderer::RenderGraphCandidateState::None ||
                                         state.LoadProblem.isEmpty() == false || drawable != state.Extraction.Revision))
    {
        return;
    }
    if (state.IsFrozen == true || state.HasFailedOutput(report.ActiveGeneration, drawable) == true || drawable == 0 ||
        (state.HasStepRequest == false && mPresentedSession == state.Session &&
         report.ActiveGeneration == mPresentedGeneration && drawable == mPresentedRevision &&
         activeOrNull->HasPendingSamples() == false && HasPendingShadowMaps() == false))
    {
        return;
    }
    state.Trace.BeginFrame(state.Active.Source.EditTrace, report.ActiveGeneration);
    state.ProducerTimeoutMilliseconds =
        activeOrNull->HasPendingSamples() == true && activeOrNull->GetSubmittedRaySamples() == 0
            ? FIRST_SAMPLE_PRODUCER_MILLISECONDS
            : MAX_PRODUCER_MILLISECONDS;
    Q_EMIT PreparingSubmission();
    state.FrameTimer = frameTimer;
    submitFrame(*activeOrNull, report.ActiveGeneration, drawable);
}

void RenderGraphPreview::submitFrame(renderer::RenderGraph& inoutGraph, uint64 generation, uint64 drawableRevision)
{
    State& state = *mState;
    rhi::SubmissionToken completion;
    const rhi::RasterStatus rendered =
        inoutGraph.Render(state.Surface, state.Active.Width, state.Active.Height, completion);
    // A refused close reports its own status, such as CapacityExceeded, so ask the graph whether it owns a frame.
    state.HasOpenSubmission = inoutGraph.HasOpenFrame();
    if (state.HasOpenSubmission == true)
    {
        state.OpenSubmissionGeneration = generation;
        state.OpenSubmissionRevision = drawableRevision;
    }
    if (state.HasOpenSubmission == true || rendered == rhi::RasterStatus::NotReady)
    {
        state.Trace.SetStage("Await graph submission admission (NotReady)");
        return;
    }
    state.FinishStep();
    if (IsAccepted(rendered) == false)
    {
        if (generation == mPresentedGeneration && drawableRevision == mPresentedRevision &&
            inoutGraph.HasPendingSamples() == false)
        {
            // Only missing shadow maps asked for this frame, so the shown one stays rather than retry it every tick.
            state.FailedOutputGeneration = generation;
            state.FailedOutputRevision = drawableRevision;
        }
        state.Trace.Cancel("render submission rejected");
        const renderer::RenderGraphExecutionReport rejected = inoutGraph.GetExecutionReport();
        if (state.Execution != renderer::RenderGraphExecution::Direct && rejected.Execution == state.Execution &&
            rejected.Result == rendered)
        {
            // The ordered lowering refused this World: name the pass, and the switch that draws it directly.
            setStatus(QStringLiteral("%1. Turn off Rendering > Ordered graph to draw this World directly.")
                          .arg(DescribeRenderGraphExecution(rejected)));
            return;
        }
        setStatus(QStringLiteral("The active generation could not render (%1); the shown frame is kept.")
                      .arg(DescribeRasterStatus(rendered)));
        return;
    }
    // The report keeps the latest ordered lowering, so a direct frame (requested, or outside the profile) shows
    // no row rather than a stale one.
    const renderer::RenderGraphExecutionReport execution = inoutGraph.GetExecutionReport();
    state.Statistics.SetExecution(
        state.Execution != renderer::RenderGraphExecution::Direct && execution.Execution == state.Execution
            ? DescribeRenderGraphExecution(execution) + QStringLiteral(" · editor grid hidden")
            : QString());
    state.Completed = {};
    Q_EMIT SubmissionRecorded(state.Active.RuntimeIdentity);
    state.RenderedGeneration = generation;
    // Progressive samples of one drawable scene keep its view even after newer revisions evict it.
    if (state.HasRenderedView == false || state.RenderedRevision != drawableRevision)
    {
        State::SubmittedView submitted;
        state.HasRenderedView = state.FindSubmittedView(drawableRevision, submitted);
        state.RenderedView = submitted.View;
        state.RenderedMembers = Move(submitted.Members);
        state.RenderedLighting.BakeKey = Move(submitted.BakeKey);
        state.RenderedLighting.BakeMode = submitted.BakeMode;
        state.RenderedLighting.SequenceRevision = submitted.SequenceRevision;
    }
    state.RenderedLighting.ProbeReceiverDraws =
        state.RenderedLighting.BakeKey.isEmpty() == false ? inoutGraph.GetReport().Resources.ProbeReceiverDraws : 0;
    state.HasRenderedDynamicDiffuse = inoutGraph.HasDrawableDynamicDiffuse();
    state.HasRenderedScreenSpaceDiffuse =
        state.RenderedView.LightingView == renderer::DeferredLightingView::IndirectDiffuse &&
        inoutGraph.HasDrawableScreenSpaceDiffuse() == true;
    state.RenderedRevision = drawableRevision;
    state.Trace.SetStage("Await producer completion (observed)");
    state.IsAwaitingProducer = true;
    state.ProducerTimer.start();
}

const RenderGraphPreviewSource& RenderGraphPreview::GetActiveSource() const noexcept
{
    return mState->Active.Source;
}
bool RenderGraphPreview::HasPresentedCatalogue() const noexcept
{
    return HasCpuStep() == false && mState->IsAttached == true && mPresentedSession == mState->Session &&
           mPresentedGeneration != 0 && mState->Activation.GetReport().ActiveGeneration == mPresentedGeneration;
}
const RenderGraphTargetCatalogue& RenderGraphPreview::GetTargetCatalogue() const noexcept
{
    return mState->Active.Catalogue;
}

void RenderGraphPreview::SetInspectionEnabled(bool isEnabled) noexcept
{
    State& state = *mState;
    if (state.IsInspectionEnabled == isEnabled)
    {
        return;
    }
    state.IsInspectionEnabled = isEnabled;
    state.Statistics.SetInspectionEnabled(isEnabled);
    state.Inspector.Cancel();
    state.InspectionTimer.invalidate();
    state.IsInspectionRequested = isEnabled == true && state.InspectedName.isEmpty() == false;
}

void RenderGraphPreview::SetInspectedTarget(const QString& name)
{
    State& state = *mState;
    // Reselecting reads again; a read already in flight for the old choice is dropped.
    state.Inspector.Cancel();
    state.InspectedName = name;
    state.InspectionTimer.invalidate();
    state.IsInspectionRequested = state.IsInspectionEnabled == true && name.isEmpty() == false;
    if (name.isEmpty() == true)
    {
        mInspected = {};
        mInspectionStatus.clear();
        mInspectedFrame = {};
        Q_EMIT TargetInspected();
    }
}

const QString& RenderGraphPreview::GetInspectedTarget() const noexcept
{
    return mState->InspectedName;
}

bool RenderGraphPreview::beginInspection()
{
    State& state = *mState;
    if (state.InspectionTimer.isValid() == true &&
        state.InspectionTimer.elapsed() < State::INSPECTION_INTERVAL_MILLISECONDS)
    {
        return false;
    }
    renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    if (activeOrNull == nullptr || HasPresentedCatalogue() == false)
    {
        return false;
    }
    LUDUS_PROFILE_SCOPE(EditorTextureInspectionSnapshot);
    const qsizetype index = state.Active.Catalogue.Find(state.InspectedName);
    if (index < 0)
    {
        state.IsInspectionRequested = false;
        mInspected = {};
        mInspectionStatus =
            QStringLiteral("%1 is not a texture of generation %2.").arg(state.InspectedName).arg(mPresentedGeneration);
        Q_EMIT TargetInspected();
        return false;
    }
    const RenderGraphTarget& target = state.Active.Catalogue.Targets[index];
    QString problem = target.UnavailableReason;
    if (CanInspectTexture(target.Width, target.Height) == false)
    {
        problem = QStringLiteral("%1 × %2 exceeds the inspection budget. Reduce the target dimensions.")
                      .arg(target.Width)
                      .arg(target.Height);
    }
    else if (target.IsDepth == false && target.Encoding != format::ColorEncoding::Rgba8Unorm)
    {
        problem = QStringLiteral("Readback requires an RGBA8 or depth target. Select a supported output.");
    }
    if (problem.isEmpty() == false)
    {
        state.IsInspectionRequested = false;
        mInspected = {};
        mInspectionStatus = target.Name + QStringLiteral(" · ") + problem;
        Q_EMIT TargetInspected();
        return false;
    }
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    const rhi::RasterStatus allocated = activeOrNull->GetResourceAllocation(target.Resource, texture, aspect);
    if (allocated == rhi::RasterStatus::NotReady)
    {
        // The producer is still running; keep the request and let the frame continue.
        return false;
    }
    state.IsInspectionRequested = false;
    if (allocated != rhi::RasterStatus::Ready)
    {
        mInspected = {};
        mInspectionStatus =
            allocated == rhi::RasterStatus::Unsupported
                ? QStringLiteral("%1 is the presentation surface, which the game host owns.").arg(target.Name)
                : QStringLiteral("%1 cannot be inspected (%2).").arg(target.Name, DescribeRasterStatus(allocated));
        Q_EMIT TargetInspected();
        return false;
    }
    state.InspectingFrame =
    {
        .Name = target.Name,
        .Graph = mPublishedOrigin.Graph,
        .Configuration = mPublishedOrigin.Configuration,
        .TargetChoice = mPublishedOrigin.TargetChoice,
        .Generation = mPresentedGeneration,
        .Revision = mPresentedRevision,
        .Frame = state.Completed.Serial,
        .Session = mPresentedSession,
        .Samples = state.Completed.Samples,
        .Transfer = target.Transfer,
        .WorldToClip = mPresentedView.WorldToClip,
        .CameraPositionWorld = mPresentedView.CameraPosition,
        .CameraForwardWorld = mPresentedView.CameraForward,
        .IsOrthographic = mPresentedView.OrthographicCamera,
        .HasCamera = mHasPresentedView,
        .IsAccumulationComplete = state.Completed.IsAccumulationComplete,
        .HasExactNames = state.Active.Catalogue.HasExactRuntimeNames,
    };
    state.InspectionTimer.start();
    QElapsedTimer inspectionCpuTimer;
    inspectionCpuTimer.start();
    const RenderTargetReadStatus started =
        state.Inspector.Begin(state.Device, state.Surface, texture, aspect, target.Width, target.Height, true);
    state.InspectionCpuMilliseconds =
        static_cast<float64>(inspectionCpuTimer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
    if (started == RenderTargetReadStatus::Pending)
    {
        return true;
    }
    state.Statistics.AddInspection(state.InspectionCpuMilliseconds,
                                   static_cast<float64>(state.InspectionTimer.nsecsElapsed()) /
                                       NANOSECONDS_PER_MILLISECOND);
    mInspected = {};
    mInspectedFrame = state.InspectingFrame;
    mInspectionStatus =
        started == RenderTargetReadStatus::Undefined
            ? QStringLiteral("%1 holds no stored contents after the frame: its last pass discards it (Store = "
                             "Discard) or nothing writes it.")
                  .arg(target.Name)
            : QStringLiteral("%1 could not be read back on this device.").arg(target.Name);
    Q_EMIT TargetInspected();
    return false;
}

void RenderGraphPreview::finishInspection()
{
    LUDUS_PROFILE_SCOPE(EditorTextureInspectionPoll);
    State& state = *mState;
    // Retire finished diagnostic bands first, leaving staging capacity for the delivered image.
    const RenderTargetReadStatus status = state.Inspector.Poll(state.Reader.IsBusy() == false);
    if (status == RenderTargetReadStatus::Pending)
    {
        return;
    }
    if (HasPresentedCatalogue() == false || state.InspectingFrame.Generation != mPresentedGeneration ||
        state.InspectingFrame.Session != mPresentedSession || state.InspectingFrame.Name != state.InspectedName)
    {
        state.Inspector.Cancel();
        return;
    }
    if (status == RenderTargetReadStatus::Complete)
    {
        mInspected = state.Inspector.TakeTexture();
        mInspectionStatus.clear();
    }
    else
    {
        state.Inspector.Cancel();
        mInspected = {};
        mInspectionStatus =
            QStringLiteral("The %1 readback failed; select it again to retry.").arg(state.InspectedName);
    }
    mInspectedFrame = state.InspectingFrame;
    Q_EMIT TargetInspected();
}

QString RenderGraphPreview::DescribeRayPathCaptureProblem() const
{
    const State& state = *mState;
    if (state.IsPaused == true)
    {
        return QStringLiteral("Resume the World graph before capturing ray paths.");
    }
    if (state.IsAttached == false)
    {
        return QStringLiteral("Start the World viewport to capture ray paths.");
    }
    const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
    if (report.ActiveGeneration == 0 || state.Active.Serial != report.ActiveGeneration || state.HasExtraction == false)
    {
        return QStringLiteral("Wait until the graph draws the World, then capture ray paths.");
    }
    switch (report.ActiveRenderer)
    {
        case renderer::RenderGraphRenderer::HardwareRayTracing:
        case renderer::RenderGraphRenderer::ComputeRayTracing:
            return {};
        case renderer::RenderGraphRenderer::Raster:
            break;
    }
    return state.ShouldForceRaster == true
               ? QStringLiteral("Ray path capture is unavailable while Force raster is selected.")
               : QStringLiteral("Ray path capture is unavailable: the drawing renderer is raster (this GPU/API has "
                                "no native ray queries, or the graph has no ray pass).");
}

bool RenderGraphPreview::FreezeRayPaths(QString& outError)
{
    State& state = *mState;
    const QString problem = DescribeRayPathCaptureProblem();
    if (problem.isEmpty() == false)
    {
        outError = problem;
        return false;
    }
    RayPathFreeze freeze;
    freeze.View = state.Extraction.View;
    freeze.ReferenceSize = state.GetReference(state.Active);
    freeze.OutputSize = {static_cast<int32>(state.Active.Width), static_cast<int32>(state.Active.Height)};
    freeze.SceneRevision = state.Extraction.Revision;
    freeze.ContentRevision = state.Extraction.ContentRevision;
    freeze.Generation = state.Active.Serial;
    freeze.GenerationIdentity = state.Active.GenerationIdentity;
    freeze.InterfaceIdentity = QByteArray(reinterpret_cast<const char*>(state.Interface.GetData()),
                                          static_cast<qsizetype>(format::IDENTITY_BYTES));
    freeze.PackagePath = state.Active.PackagePath;
    state.Freeze = Move(freeze);
    state.IsFrozen = true;
    state.StaleReason.clear();
    state.LiveView = state.Extraction.View;
    state.LiveRevision = state.Extraction.Revision;
    state.HasPendingExtraction = false;
    state.PendingExtraction = {};
    state.PendingWorldData.clear();
    state.HasPendingWorldData = false;
    state.Capture.Reset();
    Q_EMIT RayPathCaptureChanged();
    return true;
}

void RenderGraphPreview::ThawRayPaths()
{
    State& state = *mState;
    if (state.IsFrozen == false)
    {
        return;
    }
    state.Capture.Reset();
    state.IsFrozen = false;
    state.Freeze = {};
    state.StaleReason.clear();
    state.ApplyDeferredInputs();
    Q_EMIT RayPathCaptureChanged();
    Q_EMIT Changed();
}

bool RenderGraphPreview::IsRayPathFrozen() const noexcept
{
    return mState->IsFrozen;
}

const RayPathFreeze& RenderGraphPreview::GetRayPathFreeze() const noexcept
{
    return mState->Freeze;
}

void RenderGraphPreview::BeginRayPathBuild()
{
    mState->Capture.BeginBuild();
    Q_EMIT RayPathCaptureChanged();
}

void RenderGraphPreview::FailRayPathCapture(const QString& reason, bool isUnavailable)
{
    if (isUnavailable == true)
    {
        mState->Capture.SetUnavailable(reason);
    }
    else
    {
        mState->Capture.Fail(reason);
    }
    Q_EMIT RayPathCaptureChanged();
}

bool RenderGraphPreview::StartRayPathCapture(const QString& packagePath,
                                             math::Vector2 pixel,
                                             const RayPathTarget& target,
                                             uint32 sampleCount)
{
    State& state = *mState;
    if (state.IsFrozen == false || state.IsAttached == false)
    {
        state.Capture.Fail(QStringLiteral("Freeze the World viewport before tracing ray paths."));
        Q_EMIT RayPathCaptureChanged();
        return false;
    }
    QFile file(packagePath);
    if (QFileInfo(packagePath).isFile() == false || QFileInfo(packagePath).size() > MAX_PACKAGE_BYTES ||
        file.open(QIODevice::ReadOnly) == false)
    {
        state.Capture.Fail(QStringLiteral("The ray path capture package %1 is missing or unreadable.")
                               .arg(QFileInfo(packagePath).fileName()));
        Q_EMIT RayPathCaptureChanged();
        return false;
    }
    const QByteArray bytes = file.read(MAX_PACKAGE_BYTES);
    QFile names(GetTargetNamesPath(packagePath));
    const QByteArray metadata = names.open(QIODevice::ReadOnly) == true ? names.read(MAX_PACKAGE_BYTES) : QByteArray{};
    const bool isStarted = state.Capture.Start(state.Device,
                                               state.Surface,
                                               bytes,
                                               metadata,
                                               state.Extraction,
                                               state.Freeze,
                                               pixel,
                                               target,
                                               sampleCount,
                                               state.CompositeVertex,
                                               state.CompositeFragment);
    Q_EMIT RayPathCaptureChanged();
    Q_EMIT Changed();
    return isStarted;
}

const RayPathCapture& RenderGraphPreview::GetRayPathCapture() const noexcept
{
    return mState->Capture;
}

const QString& RenderGraphPreview::GetRayPathStaleReason() const noexcept
{
    return mState->StaleReason;
}

void RenderGraphPreview::markRayPathStale(const QString& reason)
{
    State& state = *mState;
    if (state.StaleReason.isEmpty() == true)
    {
        state.StaleReason = reason;
        Q_EMIT RayPathCaptureChanged();
    }
}

renderer::RenderGraphActivationReport RenderGraphPreview::GetReport() const noexcept
{
    return mState->Activation.GetReport();
}

void RenderGraphPreview::setStatus(const QString& text)
{
    const QString status = text.isEmpty() == true ? text : AppendGpuFaultPass(text, mState->Device);
    if (mStatus != status)
    {
        mStatus = status;
        Q_EMIT Changed();
    }
}

usize RenderGraphPreview::GetSurfaceChartDrawCount() const noexcept
{
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    return activeOrNull != nullptr ? activeOrNull->GetReport().Resources.SurfaceChartDraws : 0;
}

usize RenderGraphPreview::GetProbeReceiverDrawCount() const noexcept
{
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    return activeOrNull != nullptr ? activeOrNull->GetReport().Resources.ProbeReceiverDraws : 0;
}

renderer::WorldFeatureMask RenderGraphPreview::GetUnrenderedWorldFeatures() const noexcept
{
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    if (activeOrNull == nullptr)
    {
        return 0;
    }
    const renderer::WorldFeatureMask omitted = mState->ActiveItems.HasOmittedFoliage == true
                                                   ? renderer::GetWorldFeatureBit(renderer::WorldFeature::Foliage)
                                                   : renderer::WorldFeatureMask{0};
    return activeOrNull->GetReport().UnrenderedWorldFeatures | omitted;
}

QString RenderGraphPreview::GetWorldFeatureWarning() const
{
    return DescribeUnrenderedWorldFeatures(GetActiveSource().Configuration, GetUnrenderedWorldFeatures());
}

bool RenderGraphPreview::GetWorldFeatureSupport(renderer::WorldFeature feature,
                                                renderer::WorldFeatureSupport& outSupport) const noexcept
{
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    if (activeOrNull == nullptr)
    {
        return false;
    }
    outSupport = activeOrNull->GetWorldFeatureSupport(feature);
    return true;
}

renderer::SceneParticipationReport
RenderGraphPreview::GetSceneParticipationReport(renderer::SceneExtraction extraction) const noexcept
{
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    return activeOrNull != nullptr ? activeOrNull->GetSceneParticipationReport(extraction)
                                   : renderer::SceneParticipationReport{};
}

bool RenderGraphPreview::GetObjectParticipation(renderer::SceneExtraction extraction,
                                                const QString& objectId,
                                                QVector<RenderGraphParticipationRow>& outRows) const
{
    const State& state = *mState;
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    const RenderGraphWorldMembers* membersOrNull =
        state.FindMembersOrNull(GetSceneParticipationReport(extraction).SceneRevision);
    if (activeOrNull == nullptr || membersOrNull == nullptr)
    {
        return false;
    }
    QVector<renderer::SceneParticipationRecord> records;
    for (const uint64 sourceId : membersOrNull->FindSourceIds(objectId))
    {
        StaticArray<renderer::SceneParticipationRecord, format::SCENE_ROLE_COUNT> roles;
        if (activeOrNull->GetSceneParticipation(extraction, sourceId, roles) == true)
        {
            for (const renderer::SceneParticipationRecord& record : roles)
            {
                records.append(record);
            }
        }
    }
    outRows = MakeRenderGraphParticipationRows(records, ListPlanPasses(state.Active.Catalogue));
    return true;
}

QString RenderGraphPreview::FindCameraExample() const
{
    const renderer::RenderGraph* graphOrNull = mState->Activation.GetActiveOrNull();
    if (graphOrNull == nullptr)
    {
        return {};
    }
    const RenderGraphWorldMembers* membersOrNull = mState->FindMembersOrNull(graphOrNull->GetDrawableSceneRevision());
    if (membersOrNull == nullptr)
    {
        return {};
    }
    QString retained;
    QString rejected;
    for (qsizetype index = 0; index < membersOrNull->Objects.size(); ++index)
    {
        const QString& id = membersOrNull->Objects[index].Id;
        const uint64 source = static_cast<uint64>(index) + 1;
        StaticArray<renderer::SceneParticipationRecord, format::SCENE_ROLE_COUNT> roles;
        if (id.isEmpty() == true || IsTerrainWaterObjectId(id) == true ||
            graphOrNull->GetSceneParticipation(renderer::SceneExtraction::Drawing, source, roles) == false)
        {
            continue;
        }
        const renderer::SceneParticipationRecord& receiver = roles[static_cast<usize>(format::SceneRole::Receiver)];
        if (receiver.Preparation.InputCount == 0 || receiver.HasBounds == false)
        {
            continue;
        }
        if (receiver.Preparation.FirstFalseNegative.SourceId == source)
        {
            return id;
        }
        QString& example = receiver.IsOutsideView == true ? rejected : retained;
        if (example.isEmpty() == true)
        {
            example = id;
        }
    }
    return rejected.isEmpty() == true ? retained : rejected;
}

QByteArray RenderGraphPreview::GetParticipationIdentity() const
{
    const State& state = *mState;
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
    QByteArray identity;
    for (const uint64 value : {state.Session,
                               report.ActiveGeneration,
                               activeOrNull != nullptr ? activeOrNull->GetDrawableSceneRevision() : uint64{0},
                               state.UpdatedRevision,
                               static_cast<uint64>(state.ExtractionUpdateStatus),
                               static_cast<uint64>(report.Candidate),
                               state.RenderedRevision})
    {
        identity += QByteArray::number(value) + ' ';
    }
    return identity + state.LoadProblem.toUtf8();
}

QString RenderGraphPreview::GetPresentedIndirectDiffuseStatus() const
{
    return mState->IsAttached == true && mPresentedSession == mState->Session ? mPresentedIndirectDiffuseStatus
                                                                              : QString{};
}

QString RenderGraphPreview::GetDisplayStatus() const
{
    if (HasCpuStep() == true && IsPaused() == true && IsStepping() == false)
    {
        return QStringLiteral("CPU · Paused");
    }
    if (mState->LoadProblem.isEmpty() == false)
    {
        return mState->LoadProblem;
    }
    const renderer::RenderGraphActivationReport activationReport = mState->Activation.GetReport();
    const QString activationFailure =
        DescribeRenderGraphActivationFailure(activationReport, GetRejectedObjectName(activationReport.CandidateReport));
    if (activationFailure.isEmpty() == false)
    {
        return AppendGpuFaultPass(activationFailure, mState->Device);
    }
    if (mStatus.isEmpty() == false)
    {
        return mStatus;
    }
    if (mState->IsAttached == false)
    {
        return mImage.isNull() == true ? QStringLiteral("Open a World to render it here.")
                                       : QStringLiteral("Viewport paused.");
    }
    // Failures are read from the active graph, which keeps drawing while its first frame is presented or a
    // candidate prepares, so the explanation follows any progress text.
    const auto withFailures = [this](const QString& progress) {
        return mFailureText.isEmpty() == true ? progress : QStringLiteral("%1 %2").arg(progress, mFailureText);
    };
    const renderer::RenderGraph* activeOrNull = mState->Activation.GetActiveOrNull();
    QStringList drawn{activeOrNull != nullptr ? DescribeEmptyExternalInputs(*activeOrNull) : QString{}, mFailureText};
    drawn.removeAll(QString{});
    switch (mState->Activation.GetReport().Candidate)
    {
        case renderer::RenderGraphCandidateState::Preparing:
        case renderer::RenderGraphCandidateState::NeedsUpdate:
            return withFailures(QStringLiteral("Updating renderer…"));
        case renderer::RenderGraphCandidateState::Failed:
        case renderer::RenderGraphCandidateState::RestartRequired:
            break;
        case renderer::RenderGraphCandidateState::None:
            return mImage.isNull() == true && mState->HasGpuFrame == false
                       ? withFailures(QStringLiteral("Preparing renderer…"))
                       : drawn.join(QLatin1Char(' '));
    }
    return drawn.join(QLatin1Char(' '));
}

void RenderGraphPreview::pollFailures()
{
    State& state = *mState;
    renderer::RenderGraph* activeOrNull = state.Activation.GetActiveOrNull();
    if (activeOrNull == nullptr || state.Active.RayPassCount == 0 || state.FailureGeneration != state.Active.Serial)
    {
        state.Failures = {};
        state.FailureCursor = 0;
        state.IsFailureRequested = false;
        state.FailureGeneration = activeOrNull != nullptr ? state.Active.Serial : 0;
        if (mFailureText.isEmpty() == false)
        {
            mFailureText.clear();
            Q_EMIT Changed();
        }
        if (activeOrNull == nullptr || state.Active.RayPassCount == 0)
        {
            return;
        }
    }
    // A read-back in flight is collected on every tick; a new one starts at most every poll interval.
    if (state.IsFailureRequested == false && state.FailureTimer.isValid() == true &&
        state.FailureTimer.elapsed() < FAILURE_POLL_MILLISECONDS)
    {
        return;
    }
    const usize cursor = state.FailureCursor % state.Active.RayPassCount;
    renderer::RenderGraphRayFailures failures;
    const rhi::RasterStatus status = activeOrNull->PollRayFailures(state.Active.RayPasses[cursor], failures);
    if (status == rhi::RasterStatus::Pending)
    {
        state.IsFailureRequested = true;
        return;
    }
    state.IsFailureRequested = false;
    state.FailureTimer.restart();
    // Packages cooked before failure reasons (Unsupported) and passes not yet drawn report nothing.
    state.Failures[cursor] = status == rhi::RasterStatus::Ready ? failures : renderer::RenderGraphRayFailures{};
    state.FailureCursor = cursor + 1;
    usize worst = 0;
    for (usize index = 1; index < state.Active.RayPassCount; ++index)
    {
        worst = state.Failures[index].TotalPixels > state.Failures[worst].TotalPixels ? index : worst;
    }
    const renderer::RenderGraphRayFailures& summary = state.Failures[worst];
    QString text = summary.TotalPixels == 0
                       ? QString{}
                       : QStringLiteral("%1 pixels of ray pass %2 failed (the failure colour). %3")
                             .arg(QLocale().toString(static_cast<qulonglong>(summary.TotalPixels)))
                             .arg(state.Active.RayPasses[worst])
                             .arg(QString::fromUtf8(renderer::DescribeRenderGraphFailureReason(summary.MainReason)));
    if (summary.LuslBoundsLine != 0)
    {
        text += QStringLiteral(" LUSL index out of bounds at line %1.").arg(summary.LuslBoundsLine);
    }
    if (text != mFailureText)
    {
        mFailureText = text;
        Q_EMIT Changed();
    }
}

QString RenderGraphPreview::GetStatus() const
{
    const State& state = *mState;
    QStringList parts;
    if (mPresentedGeneration != 0)
    {
        parts.append(QStringLiteral("Showing generation %1 at World revision %2.")
                         .arg(mPresentedGeneration)
                         .arg(mPresentedRevision));
    }
    if (state.Active.Serial != 0 && mPresentedGeneration == state.Active.Serial && mPresentedSession == state.Session)
    {
        parts.append(state.Active.RendererStatus);
        const QSize reference = state.GetReference(state.Active);
        if (reference != state.ReferenceSize)
        {
            parts.append(QStringLiteral("Live Preview reduced the viewport from %3 × %4 to %1 × %2 pixels to "
                                        "fit the ray buffer limit. The saved graph is unchanged.")
                             .arg(reference.width())
                             .arg(reference.height())
                             .arg(state.ReferenceSize.width())
                             .arg(state.ReferenceSize.height()));
        }
    }
    if (state.Candidate.Serial != 0)
    {
        parts.append(QStringLiteral("Selected: %1").arg(state.Candidate.RendererStatus));
    }
    if (state.IsAttached == false)
    {
        parts.append(mImage.isNull() == true
                         ? QStringLiteral("Start the World viewport to provide the preview device.")
                         : QStringLiteral("The viewport device stopped; this is the last presented frame."));
    }
    else
    {
        const renderer::RenderGraphActivationReport report = state.Activation.GetReport();
        switch (report.Candidate)
        {
            case renderer::RenderGraphCandidateState::None:
                if (report.ActiveGeneration == 0 && state.RequestedPath.isEmpty() == true)
                {
                    parts.append(QStringLiteral("Cook the runtime, then choose Preview Runtime."));
                }
                else if (mPresentedSession != state.Session || mPresentedGeneration != report.ActiveGeneration)
                {
                    parts.append(QStringLiteral("Generation %1 is active; its first frame is being prepared.")
                                     .arg(report.ActiveGeneration));
                }
                break;
            case renderer::RenderGraphCandidateState::Preparing:
            case renderer::RenderGraphCandidateState::NeedsUpdate:
                parts.append(QStringLiteral("Candidate generation %1 is preparing; the shown frame is kept.")
                                 .arg(report.CandidateGeneration));
                break;
            case renderer::RenderGraphCandidateState::Failed: {
                const QString cause = DescribeRenderGraphSceneRejection(report.CandidateRejection,
                                                                        report.CandidateReport,
                                                                        GetRejectedObjectName(report.CandidateReport));
                parts.append(cause.isEmpty() == true
                                 ? QStringLiteral("Candidate generation %1 failed (%2); the shown frame is kept.")
                                       .arg(report.CandidateGeneration)
                                       .arg(DescribeRasterStatus(report.LastFailure))
                                 : QStringLiteral("Candidate generation %1 cannot draw this World. %2 The shown frame "
                                                  "is kept.")
                                       .arg(report.CandidateGeneration)
                                       .arg(cause));
                break;
            }
            case renderer::RenderGraphCandidateState::RestartRequired:
                parts.append(QStringLiteral("Candidate generation %1 was not staged: %2")
                                 .arg(report.CandidateGeneration)
                                 .arg(DescribeRenderGraphInterfaceMismatch()));
                break;
        }
    }
    if (mStatus.isEmpty() == false)
    {
        parts.append(mStatus);
    }
    return parts.join(QLatin1Char(' '));
}
} // namespace ludus::editor
