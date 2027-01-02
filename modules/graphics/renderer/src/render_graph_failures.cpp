#include "../shaders/wave_scene_layout.h"
#include "internal/render_graph_failure_words.h"
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include "../shaders/geometry_sampling_layout.h"
#include "../shaders/metropolis_layout.h"
#include "../shaders/photon_layout.h"
#include "../shaders/renderer_gpu_preview_layout.h"

// Failure reasons a graph ray kernel counts (renderer_gpu_preview.slang, CountGraphFailure). The shader codes in
// scene_shader_layout.h and this enum are one contract; see docs/development/render-graph-scene-shaders.md, "Explain
// failed pixels".
namespace ludus::graphics::renderer
{
namespace
{
using foundation::uint32;
[[nodiscard]] constexpr uint32 ToCode(RenderGraphFailureReason reason) noexcept
{
    return static_cast<uint32>(reason);
}
} // namespace
static_assert(ToCode(RenderGraphFailureReason::Unspecified) == LUDUS_SCENE_FAILURE_UNSPECIFIED);
static_assert(ToCode(RenderGraphFailureReason::InvalidRadiance) == LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
static_assert(ToCode(RenderGraphFailureReason::InterfaceVersion) == LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
static_assert(ToCode(RenderGraphFailureReason::SurfaceBudget) == LUDUS_SCENE_FAILURE_SURFACE_BUDGET);
static_assert(ToCode(RenderGraphFailureReason::VisibilityBudget) == LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
static_assert(ToCode(RenderGraphFailureReason::LineBudget) == LUDUS_SCENE_FAILURE_LINE_BUDGET);
static_assert(ToCode(RenderGraphFailureReason::InvalidRay) == LUDUS_SCENE_FAILURE_INVALID_RAY);
static_assert(ToCode(RenderGraphFailureReason::Traversal) == LUDUS_SCENE_FAILURE_TRAVERSAL);
static_assert(ToCode(RenderGraphFailureReason::RandomExhausted) == LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED);
static_assert(ToCode(RenderGraphFailureReason::InvalidArgument) == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
static_assert(ToCode(RenderGraphFailureReason::LightSample) == LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
static_assert(ToCode(RenderGraphFailureReason::StorageCapacity) == LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
static_assert(ToCode(RenderGraphFailureReason::StoredRecord) == LUDUS_SCENE_FAILURE_STORED_RECORD);
static_assert(ToCode(RenderGraphFailureReason::SceneData) == LUDUS_SCENE_FAILURE_SCENE_DATA);
static_assert(ToCode(RenderGraphFailureReason::InvalidWeight) == LUDUS_SCENE_FAILURE_INVALID_WEIGHT);
static_assert(ToCode(RenderGraphFailureReason::BsdfOnlyLights) == LUDUS_SCENE_FAILURE_BSDF_ONLY_LIGHTS);
static_assert(ToCode(RenderGraphFailureReason::PrimaryMaterial) == LUDUS_SCENE_FAILURE_PRIMARY_MATERIAL);
static_assert(ToCode(RenderGraphFailureReason::WaveDirection) == LUDUS_SCENE_FAILURE_WAVE_DIRECTION);
static_assert(ToCode(RenderGraphFailureReason::WaveResolution) == LUDUS_SCENE_FAILURE_WAVE_RESOLUTION);
static_assert(ToCode(RenderGraphFailureReason::WaveCapacity) == LUDUS_SCENE_FAILURE_WAVE_CAPACITY);
static_assert(ToCode(RenderGraphFailureReason::WavePropagationCapacity) ==
              LUDUS_SCENE_FAILURE_WAVE_PROPAGATION_CAPACITY);
static_assert(ToCode(RenderGraphFailureReason::WaveConnection) == LUDUS_SCENE_FAILURE_WAVE_CONNECTION);
static_assert(ToCode(RenderGraphFailureReason::GeometrySamplingLights) == LUDUS_SCENE_FAILURE_GEOMETRY_SAMPLING_LIGHTS);
static_assert(ToCode(RenderGraphFailureReason::GeometryStatisticsCapacity) ==
              LUDUS_SCENE_FAILURE_GEOMETRY_STATISTICS_CAPACITY);
static_assert(ToCode(RenderGraphFailureReason::FixedDimensionMaterial) == LUDUS_SCENE_FAILURE_FIXED_DIMENSION_MATERIAL);
static_assert(RENDER_GRAPH_FAILURE_AUTHORED_FIRST == LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
static_assert(ToCode(RenderGraphFailureReason::PhotonCamera) == LUDUS_SCENE_FAILURE_PHOTON_CAMERA);
static_assert(ToCode(RenderGraphFailureReason::PhotonCapacity) == LUDUS_SCENE_FAILURE_PHOTON_CAPACITY);
static_assert(ToCode(RenderGraphFailureReason::PhotonDispatch) == LUDUS_SCENE_FAILURE_PHOTON_DISPATCH);
static_assert(MAX_RENDER_GRAPH_FAILURE_REASONS == LUDUS_SCENE_FAILURE_REASON_COUNT);
static_assert(ToCode(RenderGraphFailureReason::LuslBounds) == LUDUS_SCENE_FAILURE_LUSL_BOUNDS);
static_assert(ToCode(RenderGraphFailureReason::WaveInterface) == LUDUS_SCENE_FAILURE_WAVE_INTERFACE);
static_assert(ToCode(RenderGraphFailureReason::WaveOperatorSettings) == LUDUS_SCENE_FAILURE_WAVE_OPERATOR_SETTINGS);
static_assert(ToCode(RenderGraphFailureReason::HitRecord) == LUDUS_SCENE_FAILURE_HIT_RECORD);
static_assert(LUDUS_GRAPH_FAILURE_WORDS == MAX_RENDER_GRAPH_FAILURE_REASONS + 1);

RenderGraphRayFailures internal::DecodeGraphFailures(const GraphFailureWords& words) noexcept
{
    RenderGraphRayFailures result;
    result.LuslBoundsLine = words[LUDUS_GRAPH_FAILURE_BOUNDS_LINE_WORD];
    for (uint32 reason = 0; reason < MAX_RENDER_GRAPH_FAILURE_REASONS; ++reason)
    {
        result.Pixels[reason] = words[reason];
        result.TotalPixels += words[reason];
        result.MainReason = words[reason] > words[result.MainReason] ? reason : result.MainReason;
    }
    return result;
}

const char* DescribeRenderGraphFailureReason(uint32 reason) noexcept
{
    if (reason >= MAX_RENDER_GRAPH_FAILURE_REASONS)
    {
        return "";
    }
    if (reason >= RENDER_GRAPH_FAILURE_AUTHORED_FIRST)
    {
        return "An authored shader reported its own failure reason with FailSceneQuery; see that shader's reason "
               "codes.";
    }
    switch (static_cast<RenderGraphFailureReason>(reason))
    {
        case RenderGraphFailureReason::WaveCapacity:
            return "The optical connection exceeds its region workspace: 256 triangles per region or, with "
                   "multiple-edge "
                   "UTD, eight candidate edges in at most three successive regions. Reduce wavelength to narrow the "
                   "probe, select single-edge UTD (WT_OPTICAL_CONNECTION 1) or use the geometric output; no partial "
                   "field was accepted.";
        case RenderGraphFailureReason::WavePropagationCapacity:
            return "The optical connection crosses too many successive regions. Increase wavelength to widen the "
                   "interaction depth or shorten the connection; no partial field was accepted.";
        case RenderGraphFailureReason::WaveInterface:
            return "An optical connection relayed through glass met dielectrics that disagree about one leg's medium, "
                   "such as touching or nested glass of different indices, or more than eight glass events. "
                   "Separate the surfaces or give touching glass one index; no sample was accepted.";
        case RenderGraphFailureReason::WaveOperatorSettings:
            return "The wave settings (WT_OPTICAL_CONNECTION, WT_BIDIRECTIONAL) select an optical operator that this "
                   "ray kernel does not compile, or WT_BIDIRECTIONAL 2 meets WT_POLARIZATION 1: light subpaths "
                   "estimate scalar transport only. Set WT_BIDIRECTIONAL to 1 or WT_POLARIZATION to 0, recook the "
                   "graph from the current SDK, or choose another operator in Graph settings; no sample was "
                   "accepted.";
        case RenderGraphFailureReason::WaveConnection:
            return "The optical connection needs a finite positive distance and wavelength no greater than distance / "
                   "32. Reduce wavelength or move coincident light and surface endpoints apart.";
        case RenderGraphFailureReason::WaveDirection:
            return "The Gaussian illuminator has a zero propagation direction. Set at least one WT_DIRECTION_X, "
                   "WT_DIRECTION_Y or WT_DIRECTION_Z component to a nonzero value in Graph settings.";
        case RenderGraphFailureReason::WaveResolution:
            return "The Fresnel phase changes by more than pi/2 per aperture cell. Increase WT_RESOLUTION, "
                   "reduce the integration half extents, increase the wavelength or move the receiver farther "
                   "from the screen in Graph settings and the World.";
        case RenderGraphFailureReason::PhotonDispatch:
            return "Guided ReSTIR FG+ needs a whole-image dispatch. Set the ray tile count to one; for an "
                   "automatically "
                   "tiled frame capture, reduce resolution or select another render graph.";
        case RenderGraphFailureReason::PhotonCamera:
            return "Guided ReSTIR FG+ backprojects photons through a perspective camera. Select a perspective camera "
                   "or use another render graph for orthographic views.";
        case RenderGraphFailureReason::PhotonCapacity:
            return "Guided ReSTIR FG+ requires its 64 MiB photon pool, at most 32768 light records, and at least one "
                   "render pixel per finite light. Restore the template pool size, reduce the light count, or increase "
                   "RenderSize to cover the lights. The authoring guide lists the buffer layout and limits.";
        case RenderGraphFailureReason::GeometrySamplingLights:
            return "One-more-vertex geometry sampling requires mesh emitters. Select a graph supporting analytic and "
                   "environment lighting, or explicitly replace those sources with emissive meshes.";
        case RenderGraphFailureReason::GeometryStatisticsCapacity:
            return "The hierarchy Buffer is too small. Increase its Bytes to at least 16 + 128 times the scene BVH "
                   "node count + 16 times the triangle count, or reduce scene geometry. Rebuild to prepare its "
                   "statistics.";
        case RenderGraphFailureReason::BsdfOnlyLights:
            return "This BSDF-only path template cannot sample analytic lights. Select a light-sampling graph, or "
                   "replace the analytic lights with authored emissive meshes or an environment.";
        case RenderGraphFailureReason::PrimaryMaterial:
            return "This transport template does not support coated-diffuse internal random walks. Select a "
                   "renderer supporting coatings, or explicitly author a diffuse or conductor material.";
        case RenderGraphFailureReason::LuslBounds:
            return "A LUSL index exceeded the array, vector or matrix bounds. Check the index at the reported line.";
        case RenderGraphFailureReason::FixedDimensionMaterial:
            return "This pass requires continuous reflection with a fixed three-value sampler. Select a graph "
                   "that supports the assigned material, or assign diffuse, rough conductor, their Mix or a "
                   "project BRDF that declares fixed_dimension_reflection.";
        case RenderGraphFailureReason::Unspecified:
            return "A shader set queries.HasFailed without a reason. Building the graph lists each such line as a "
                   "RenderGraphBuildReasonlessFailure warning; call FailSceneQuery there with a reason to name the "
                   "failing check.";
        case RenderGraphFailureReason::InvalidRadiance:
            return "A sample returned non-finite or negative radiance, such as a division by a zero probability.";
        case RenderGraphFailureReason::InterfaceVersion:
            return "The graph's ray shader package was compiled for another scene interface or scene kernel version "
                   "than this renderer packs, or a triangle-only (interface v1) query or adapter met a non-triangle "
                   "primitive or query view. Rebuild the graph against the installed renderer, and use the v2 "
                   "TraceClosestInteraction and TestRayVisibility queries for scenes with other representations.";
        case RenderGraphFailureReason::SurfaceBudget:
            return "A shader traced more surface rays than scene_interface.surface_queries allows. Raise the budget "
                   "or trace fewer rays per sample.";
        case RenderGraphFailureReason::VisibilityBudget:
            return "A shader traced more shadow rays than scene_interface.visibility_queries allows. Estimators that "
                   "test every emissive triangle need a budget that grows with the scene's lights; the "
                   "polygonal-light template needs two per triangle, and wave tracing's WT_BIDIRECTIONAL 2 admits "
                   "at most four WT_PATH_VERTICES. Raise the budget, capture with the capture profile, lower "
                   "WT_PATH_VERTICES, or use an estimator that samples a fixed number of lights.";
        case RenderGraphFailureReason::LineBudget:
            return "A shader made more line visibility queries than scene_interface.line_queries allows.";
        case RenderGraphFailureReason::InvalidRay:
            return "A shader traced a ray with a non-unit direction or an invalid distance range, or a visibility "
                   "query at a mesh edge (EdgeHit) grazed or ran along a face of that edge, had coincident endpoints, "
                   "or found another surface touching the edge point. Skip a diffraction edge when the light or the "
                   "receiver lies in the plane of one of its faces, and weld or separate meshes that touch at it.";
        case RenderGraphFailureReason::Traversal:
            return "Ray traversal could not finish: the scene's BVH is deeper than its stack, or a distance field "
                   "needed "
                   "more than its Maximum steps to decide a hit or a miss. Pick the field in the viewport to see how "
                   "far "
                   "its march got, then raise its Maximum steps.";
        case RenderGraphFailureReason::RandomExhausted:
            return "A shader drew more random numbers in one sample than the stream provides.";
        case RenderGraphFailureReason::InvalidArgument:
            return "A scene function received an out-of-range or degenerate input, such as an empty sampling range.";
        case RenderGraphFailureReason::LightSample:
            return "No light could be selected or sampled for a shadow ray.";
        case RenderGraphFailureReason::StorageCapacity:
            return "A graph storage buffer, such as hit records or reservoirs, has fewer entries than the pixels that "
                   "use it. Size it from the render size.";
        case RenderGraphFailureReason::StoredRecord:
            return "A pass read per-pixel data (a hit record, reservoir or visibility-buffer texel) that an earlier "
                   "pass did not write for this pixel, frame or scene. Check that its producer runs first.";
        case RenderGraphFailureReason::SceneData:
            return "A scene lookup returned an invalid triangle, surface or material, such as a degenerate triangle, "
                   "a zero shading normal, or a distance field too thin to have a normal where the ray met it. Give "
                   "such "
                   "a field a thickness or a radius.";
        case RenderGraphFailureReason::HitRecord:
            return "A scene query v2 hit record or interaction came from another scene generation, named an unknown "
                   "representation or codec, or held a malformed payload. Store records with EncodeSceneHitRecord "
                   "in the same frame that decodes them, and keep the producer and reader passes in one graph. A "
                   "visibility query also reports it for an EdgeHit that is stale or edited: call MakeEdgeHit again "
                   "in the current scene and pass its Ready result unchanged.";
        case RenderGraphFailureReason::InvalidWeight:
            return "A sampling weight, probability or PDF was non-finite or negative, or zero where it must be "
                   "positive.";
    }
    return "An unrecognized failure reason; the renderer may be older than the graph.";
}
} // namespace ludus::graphics::renderer
