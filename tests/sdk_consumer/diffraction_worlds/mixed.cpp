// The installed mixed-World control. Keep the World data, RGB path records and coherent detector
// records separate. compare.py checks every path across packages and on a second invocation.
#include "experiment.h"

#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>

#include <cstdio>

namespace diffraction
{
namespace
{
constexpr uint32 SCREEN = 0;
constexpr uint32 PLANE = 1;
constexpr uint32 FIELD = 2;
constexpr StaticArray<math::Vector3, QUAD_VERTICES> PLANE_MESH{
    {{-0.5F, 0, -0.5F}, {-0.5F, 0, 0.5F}, {0.5F, 0, 0.5F}, {0.5F, 0, -0.5F}}};

bool ReadScalar(JsonValue values, std::string_view key, float32& outValue) noexcept
{
    float64 number = 0;
    if (ReadNumber(values, key, number) == false)
    {
        return false;
    }
    outValue = static_cast<float32>(number);
    return math::IsFinite(outValue);
}

bool ReadColor(JsonValue values, math::Vector3& outColor) noexcept
{
    return ReadScalar(values, "r", outColor.X) == true && ReadScalar(values, "g", outColor.Y) == true &&
           ReadScalar(values, "b", outColor.Z) == true;
}

bool ReadMaterial(JsonValue values, renderer::SceneShaderMaterial& outMaterial) noexcept
{
    return ReadColor(values, outMaterial.BaseColor) == true &&
           ReadScalar(values, "roughness", outMaterial.Roughness) == true &&
           ReadScalar(values, "metallic", outMaterial.Metallic) == true;
}
} // namespace

bool ReadMember(JsonValue components, const Placement& placement, uint64 sourceId, Experiment& inoutExperiment) noexcept
{
    const JsonValue light = components.Get("light");
    if (light.Valid() == true)
    {
        return ReadColor(light, inoutExperiment.Light.Color) == true &&
               ReadScalar(light, "range", inoutExperiment.Light.Range) == true;
    }
    const JsonValue screen = components.Get("analyticSurface");
    if (screen.Valid() == true)
    {
        return ReadMaterial(screen, inoutExperiment.Materials[SCREEN]);
    }
    bool isEnabled = false;
    const JsonValue detector = components.Get("virtualDetector");
    if (detector.Valid() == true)
    {
        return detector.Get("enabled").Boolean(isEnabled) == true && isEnabled == true;
    }
    if (placement.TurnDegrees != 0)
    {
        return false;
    }
    const JsonValue mesh = components.Get("renderable");
    if (mesh.Valid() == true)
    {
        std::string_view name;
        std::string_view texture;
        std::string_view mode;
        const JsonValue coverage = mesh.Get("coverage");
        if (inoutExperiment.MeshCount != 0 || coverage.Get("mode").String(mode) == false || mode != "opaque" ||
            ReadScalar(coverage.Get("values"), "Mask.Threshold", inoutExperiment.MaskThreshold) == false ||
            mesh.Get("mesh").String(name) == false || name != "mesh.plane" ||
            mesh.Get("texture").String(texture) == false || texture.empty() == false ||
            mesh.Get("visible").Boolean(isEnabled) == false || isEnabled == false)
        {
            return false;
        }
        inoutExperiment.MeshCount = 1;
        inoutExperiment.Blocker.Geometry = {PLANE_MESH.GetData(), QUAD_VERTICES, INDICES.GetData(), QUAD_INDICES};
        inoutExperiment.Blocker.MaterialBindings = {&PLANE, 1};
        inoutExperiment.Item.SourceId = sourceId;
        inoutExperiment.Item.MeshToWorld = {{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}}, ToFloat(placement.PositionWorld)};
        return ReadMaterial(mesh, inoutExperiment.Materials[PLANE]);
    }
    const JsonValue values = components.Get("distanceField");
    renderer::BoundedField& field = inoutExperiment.Field;
    uint64 steps = 0;
    if (values.Valid() == false || inoutExperiment.HasField == true ||
        values.Get("enabled").Boolean(isEnabled) == false || isEnabled == false ||
        values.Get("maximumSteps").Integer(steps) == false || steps > renderer::MAX_BOUNDED_FIELD_STEPS ||
        values.Get("excludeDiffraction").Boolean(field.IsBoundaryExcluded) == false)
    {
        return false;
    }
    inoutExperiment.HasField = true;
    field.SourceId = sourceId;
    field.MaximumSteps = static_cast<uint32>(steps);
    field.MaterialIndex = FIELD;
    field.FieldToWorld.Translation = ToFloat(placement.PositionWorld);
    return ReadScalar(values, "halfX", field.HalfExtent.X) == true &&
           ReadScalar(values, "halfY", field.HalfExtent.Y) == true &&
           ReadScalar(values, "halfZ", field.HalfExtent.Z) == true &&
           ReadScalar(values, "radius", field.Radius) == true &&
           ReadMaterial(values, inoutExperiment.Materials[FIELD]) == true &&
           renderer::IsBoundedFieldValid(field) == true;
}

namespace
{
bool DrawPaths(GraphRun& inoutRun, const Experiment& experiment, bool hasMovedCamera) noexcept
{
    // The shared-primary fixture reserves 12288 records of four four-word vectors.
    constexpr usize RECORD_BYTES = 16 * sizeof(uint32);
    constexpr usize CAPACITY = 12288 * RECORD_BYTES;
    const math::Vector3 eyeWorld{hasMovedCamera == true ? -0.045F : -0.02F, 0, 0.17F};
    renderer::ViewDescription camera;
    camera.CameraPosition = eyeWorld;
    camera.CameraForward = {0, 0, -1};
    camera.OrthographicCamera = false;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    math::Matrix4 look;
    math::Matrix4 projection;
    if (math::TryLookAt(eyeWorld, eyeWorld + camera.CameraForward, {0, 1, 0}, look) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(1.05F, 1, 0.01F, 10, projection) != math::MathStatus::Success)
    {
        return false;
    }
    camera.WorldToClip = projection * look;
    Array<uint8> records;
    if (DrawRecords(inoutRun, experiment, camera, CAPACITY, EXTENT * EXTENT * RECORD_BYTES, records) == false)
    {
        return Refuse("Cannot read the shared path estimator's raw records.");
    }
    std::FILE* fileOrNull = std::fopen("paths.bin", inoutRun.Revision == 1 ? "wb" : "ab");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const usize written = std::fwrite(records.GetData(), 1, records.GetSize(), fileOrNull);
    return std::fclose(fileOrNull) == 0 && written == records.GetSize();
}

bool DrawWave(GraphRun& inoutRun, const Experiment& experiment) noexcept
{
    renderer::RenderGraphSceneDescription scene;
    scene.SourceGeneration = inoutRun.Revision + 1;
    scene.HasMaterialInterface = true;
    scene.Meshes = {&experiment.Blocker, 1};
    scene.Items = {&experiment.Item, 1};
    scene.Inputs = MakeInputs(experiment);
    const renderer::OpticalBoundary boundary{{experiment.Surfaces[0].SourceId, scene.SourceGeneration},
                                             renderer::OpticalBoundaryModel::AnalyticLine};
    using Method = renderer::OpticalIntegration;
    constexpr StaticArray<Method, LUDUS_SLICE_METHOD_COUNT> METHODS{{Method::Slice, Method::Uniform, Method::Midpoint}};
    Powers powers{};
    for (usize index = 0; index < powers.GetSize(); ++index)
    {
        renderer::OpticalPower& power = powers[index];
        if (renderer::MeasureBoundaryPower(scene, SCENE_BYTES, boundary, METHODS[index], LUDUS_SLICE_KEY, power) !=
            Status::Ready)
        {
            return Refuse("Cannot evaluate the selected boundary in the saved World.");
        }
        LUDUS_LOG_INFO(LOG_DIFFRACTION,
                       "cpu,{},{},{},{},{},{},{},{},{},{}",
                       scene.SourceGeneration,
                       index,
                       power.Mean,
                       power.SecondMoment,
                       power.WithoutInterference,
                       power.Probe.Real,
                       power.Probe.Imaginary,
                       power.Nulls,
                       LUDUS_SLICE_DRAWS,
                       LUDUS_SLICE_KEY);
    }
    const renderer::OpticalConnection connection{experiment.Light.SourceId, experiment.Detector.SourceId, true, true};
    return CheckMeasurement(connection, powers[0]) == true && CheckSlice(inoutRun, experiment, powers) == true;
}

bool CheckRejection(GraphRun& inoutRun, const Experiment& accepted) noexcept
{
    Experiment invalid = accepted;
    invalid.Field.IsBoundaryExcluded = false;
    renderer::RenderGraphSceneDescription scene;
    scene.SourceGeneration = inoutRun.Revision + 1;
    scene.HasMaterialInterface = true;
    scene.Meshes = {&invalid.Blocker, 1};
    scene.Items = {&invalid.Item, 1};
    scene.Inputs = MakeInputs(invalid);
    const renderer::OpticalBoundary boundary{{invalid.Surfaces[0].SourceId, scene.SourceGeneration},
                                             renderer::OpticalBoundaryModel::AnalyticLine};
    if (renderer::ValidateOpticalBoundary(scene, boundary) != renderer::OpticalBoundaryStatus::MissingFieldBoundary)
    {
        return Refuse("An unmodelled Field cannot supply edges.");
    }
    // Also submit a bad extraction to the active graph. The previous generation must still draw.
    invalid.Field.MaximumSteps = 0;
    renderer::RenderGraphReport report;
    renderer::ViewDescription view;
    view.OrthographicCamera = true;
    const Status rejected = inoutRun.Activation.Update(scene.Meshes,
                                                       scene.Items,
                                                       {&view, 1},
                                                       scene.SourceGeneration,
                                                       renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                       report,
                                                       &scene.Inputs);
    renderer::RenderGraph* graphOrNull = inoutRun.Activation.GetActiveOrNull();
    LUDUS_LOG_INFO(LOG_DIFFRACTION,
                   "rejected,{},{}",
                   static_cast<uint32>(rejected),
                   report.SceneDiagnostics.ErrorSourceId);
    return rejected == Status::InvalidDescription && report.SceneDiagnostics.ErrorSourceId == accepted.Field.SourceId &&
           graphOrNull != nullptr && RenderAccepted(inoutRun) == true &&
           graphOrNull->GetSceneParticipationReport(renderer::SceneExtraction::Drawing).SceneRevision ==
               inoutRun.Revision;
}
} // namespace

bool RunMixed(GraphRun& inoutRun, const Experiment& saved, bool isOptical) noexcept
{
    if (saved.MeshCount != 1 || saved.HasField == false || saved.SurfaceCount != 1 ||
        saved.Field.IsBoundaryExcluded == false || inoutRun.UniformCount > 1)
    {
        return Refuse(
            "Use the mixed World with one plane, one screen and one visibility-only Field boundary exclusion.");
    }
    Experiment experiment = saved;
    experiment.Surfaces[0].MaterialIndex = SCREEN;
    experiment.Item.Uniforms = {&experiment.MaskThreshold, inoutRun.UniformCount};
    for (const std::string_view state : {"clear", "moved", "removed", "restored", "pan", "incident", "outgoing"})
    {
        if (state == "moved")
        {
            experiment.Field.FieldToWorld.Translation.X = -0.035F;
        }
        experiment.HasField = state != "removed";
        if (state == "incident" || state == "outgoing")
        {
            // For the first midpoint these thin strips clip one edge leg and spare the direct ray.
            experiment.Field.HalfExtent = {0.002F, 0.125F, 0.001F};
            experiment.Field.FieldToWorld.Translation =
                state == "incident" ? math::Vector3{-0.03125F, 0, 0.25F} : math::Vector3{0, 0, -0.5F};
        }
        const uint64 start = time::NowTicks();
        if ((isOptical == true ? DrawWave(inoutRun, experiment) : DrawPaths(inoutRun, experiment, state == "pan")) ==
            false)
        {
            return false;
        }
        const uint64 elapsed = time::NowTicks() - start;
        renderer::RenderGraph* graphOrNull = inoutRun.Activation.GetActiveOrNull();
        if (graphOrNull == nullptr)
        {
            return false;
        }
        const renderer::SceneParticipationReport report =
            graphOrNull->GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
        if (report.SceneRevision != inoutRun.Revision || report.Members != (experiment.HasField == true ? 3U : 2U))
        {
            return Refuse("The drawable extraction differs from the submitted World.");
        }
        LUDUS_LOG_INFO(LOG_DIFFRACTION,
                       "state,{},{},{},{},{},{}",
                       inoutRun.Revision,
                       state,
                       report.Members,
                       report.MembersOutsideView,
                       elapsed,
                       report.SubmissionNanoseconds);
        for (usize role = 0; role < report.Counts.GetSize(); ++role)
        {
            const StaticArray<uint32, renderer::SCENE_PARTICIPATION_COUNT>& counts = report.Counts[role];
            LUDUS_LOG_INFO(LOG_DIFFRACTION,
                           "role,{},{},{},{},{},{},{},{}",
                           inoutRun.Revision,
                           role,
                           counts[0],
                           counts[1],
                           counts[2],
                           counts[3],
                           counts[4],
                           counts[5]);
        }
        if (state == "restored" && CheckRejection(inoutRun, experiment) == false)
        {
            return Refuse("A rejected update must preserve the active generation.");
        }
    }
    return true;
}
} // namespace diffraction
