#include "ludus_scene_reader.h"

#include "../front_end_support.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::scene_cook::importers::ludus_scene
{
namespace
{
using scene_source::SceneSource;
using scene_source::SceneSourceError;
using scene_source::SceneSourceStatus;
using scene_source::SourceLight;
using scene_source::SourceLightKind;
using scene_source::SourceMaterial;
using scene_source::SourceMaterialModel;
using scene_source::SourceObject;

[[nodiscard]] std::string_view GetModelName(SourceMaterialModel model) noexcept
{
    if (model == SourceMaterialModel::Mix)
    {
        return "mix";
    }
    if (model == SourceMaterialModel::ProjectBrdf)
    {
        return "project_brdf";
    }
    if (model == SourceMaterialModel::Program)
    {
        return "program";
    }
    if (model == SourceMaterialModel::MediumInterface)
    {
        return "medium_interface";
    }
    if (model == SourceMaterialModel::HairCard)
    {
        return "hair_card";
    }
    if (model == SourceMaterialModel::Eye)
    {
        return "eye";
    }
    if (model == SourceMaterialModel::Skin)
    {
        return "skin";
    }
    if (model == SourceMaterialModel::CoatedConductor)
    {
        return "coated_conductor";
    }
    return model == SourceMaterialModel::Diffuse ? "diffuse" : "metallic_roughness";
}

void CopyRgb(math::Vector3d value, float64 (&outRgb)[IR_RGB_CHANNEL_COUNT]) noexcept
{
    outRgb[0] = value.X;
    outRgb[1] = value.Y;
    outRgb[2] = value.Z;
}

/// Map a point light onto the IR. Strength keeps the authored RGB and Scale its luminance, so the cook's
/// luminance normalization stores the intensity unchanged.
[[nodiscard]] Status AddLight(const SourceLight& source, SceneIr& inoutScene) noexcept
{
    LUDUS_ASSERT(source.Kind == SourceLightKind::Point);
    IrAnalyticLight light;
    light.Kind = IrLightKind::Point;
    light.Strength = source.IntensityRgb;
    float64 rgb[IR_RGB_CHANNEL_COUNT] = {};
    CopyRgb(source.IntensityRgb, rgb);
    light.Scale = ComputeRec709Luminance(rgb);
    light.PositionWorld = source.PositionWorld;
    light.SourceFile = 0;
    ++inoutScene.Lights.Point;
    return inoutScene.AnalyticLights.TryAdd(light) == true ? Status::Ok : Status::OutOfMemory;
}

[[nodiscard]] bool IsEmitting(const SourceMaterial& material) noexcept
{
    return material.EmittedRadiance.X > 0.0 || material.EmittedRadiance.Y > 0.0 || material.EmittedRadiance.Z > 0.0;
}

[[nodiscard]] Status AddMaterial(const SourceMaterial& source, SceneIr& inoutScene) noexcept
{
    IrMaterial material;
    if (material.Name.TryAssign(source.Name.GetView()) != foundation::StringStatus::Ok ||
        material.SourceType.TryAssign(GetModelName(source.Model)) != foundation::StringStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    CopyRgb(source.BaseColor, material.BaseColour);
    material.IsUntexturedReflectanceExact = true;
    material.Metallic = source.Metallic;
    material.Roughness = source.Roughness;
    material.Scattering.Model = source.Model == SourceMaterialModel::Diffuse
                                    ? scene_format::MaterialModel::Diffuse
                                    : scene_format::MaterialModel::MetallicRoughness;
    if (source.Model == SourceMaterialModel::Mix)
    {
        material.Metallic = source.MixWeight;
        material.Roughness = math::Sqrt(source.Conductor.Alpha);
        material.Scattering.Model = scene_format::MaterialModel::DiffuseConductorMix;
        material.Scattering.AlphaU = static_cast<float32>(source.Conductor.Alpha);
        material.Scattering.AlphaV = material.Scattering.AlphaU;
        material.Scattering.Eta = {{static_cast<float32>(source.Conductor.Eta.X),
                                    static_cast<float32>(source.Conductor.Eta.Y),
                                    static_cast<float32>(source.Conductor.Eta.Z)}};
        material.Scattering.K = {{static_cast<float32>(source.Conductor.Extinction.X),
                                  static_cast<float32>(source.Conductor.Extinction.Y),
                                  static_cast<float32>(source.Conductor.Extinction.Z)}};
        material.Scattering.IndexSpectrum = source.Conductor.IndexSpectrum;
    }
    if (source.Model == SourceMaterialModel::ProjectBrdf)
    {
        material.Scattering.Model = scene_format::MaterialModel::ProjectBrdf;
        material.Scattering.Eta = {{static_cast<float32>(source.Brdf.Weights.X),
                                    static_cast<float32>(source.Brdf.Weights.Y),
                                    static_cast<float32>(source.Brdf.Weights.Z)}};
        material.Scattering.K = {{static_cast<float32>(source.Brdf.Powers.X),
                                  static_cast<float32>(source.Brdf.Powers.Y),
                                  static_cast<float32>(source.Brdf.Powers.Z)}};
        material.Scattering.CoatingThickness = source.Brdf.HasFixedDimensionReflection == true ? 1.0F : 0.0F;
    }
    if (source.Model == SourceMaterialModel::Program)
    {
        material.Scattering.Model = scene_format::MaterialModel::Program;
        material.Program = source.Program;
    }
    if (source.Model == SourceMaterialModel::MediumInterface)
    {
        // The boundary keeps every scattering default; K carries the enclosed medium's absorption.
        material.Scattering.Model = scene_format::MaterialModel::MediumInterface;
        material.Scattering.K = {{static_cast<float32>(source.MediumAbsorptionPerWorld.X),
                                  static_cast<float32>(source.MediumAbsorptionPerWorld.Y),
                                  static_cast<float32>(source.MediumAbsorptionPerWorld.Z)}};
    }
    if (source.Model == SourceMaterialModel::HairCard)
    {
        // Hair reflects as a dielectric; the scattering slots carry the strand controls.
        material.Metallic = 0.0;
        material.Scattering = scene_format::MakeHairCardScattering(source.HairCard);
    }
    if (source.Model == SourceMaterialModel::Eye)
    {
        material.Metallic = 0;
        material.Scattering = scene_format::MakeEyeScattering(source.Eye);
    }
    if (source.Model == SourceMaterialModel::Skin)
    {
        // Skin reflects through the metallic/roughness dielectric lobes; K carries the scattering distance.
        material.Metallic = 0.0;
        material.Scattering.Model = scene_format::MaterialModel::Skin;
        material.Scattering.K = {{static_cast<float32>(source.ScatteringDistance.X),
                                  static_cast<float32>(source.ScatteringDistance.Y),
                                  static_cast<float32>(source.ScatteringDistance.Z)}};
    }
    if (source.Model == SourceMaterialModel::CoatedConductor)
    {
        // The coat fills the coated-diffuse fields and the conductor the conductor fields; AlphaU is the coat's
        // alpha and AlphaV the conductor's (docs/architecture/renderer-systems.md, "Coated conductor layer").
        material.Scattering.Model = scene_format::MaterialModel::CoatedConductor;
        material.Scattering.AlphaU = static_cast<float32>(source.Coat.Alpha);
        material.Scattering.AlphaV = static_cast<float32>(source.Conductor.Alpha);
        material.Scattering.CoatingEta = static_cast<float32>(source.Coat.Eta);
        material.Scattering.CoatingThickness = static_cast<float32>(source.Coat.Thickness);
        material.Scattering.Eta = {{static_cast<float32>(source.Conductor.Eta.X),
                                    static_cast<float32>(source.Conductor.Eta.Y),
                                    static_cast<float32>(source.Conductor.Eta.Z)}};
        material.Scattering.K = {{static_cast<float32>(source.Conductor.Extinction.X),
                                  static_cast<float32>(source.Conductor.Extinction.Y),
                                  static_cast<float32>(source.Conductor.Extinction.Z)}};
    }
    material.SourceFile = 0;
    return inoutScene.Materials.TryAdd(static_cast<IrMaterial&&>(material)) == true ? Status::Ok : Status::OutOfMemory;
}

/// Append one polygon as a fan from its first corner, with its own vertices and flat normal.
[[nodiscard]] Status AddPolygon(const SourceObject& object, std::span<const uint32> corners, IrMesh& inoutMesh) noexcept
{
    // Use the first corner as the origin of the oriented area sum, as in SceneSource validation.
    const math::Vector3d originWorld = object.PositionsWorld[corners[0]];
    math::Vector3d normal{};
    for (usize i = 1; i + 1 < corners.size(); ++i)
    {
        const math::Vector3d firstEdgeWorld = object.PositionsWorld[corners[i]] - originWorld;
        const math::Vector3d secondEdgeWorld = object.PositionsWorld[corners[i + 1]] - originWorld;
        normal = normal + math::Cross(firstEdgeWorld, secondEdgeWorld);
    }
    // SceneSource admits only polygons with nonzero area.
    normal = normal * (1.0 / math::Length(normal));
    const uint32 first = static_cast<uint32>(inoutMesh.GetVertexCount());
    for (const uint32 corner : corners)
    {
        const math::Vector3d position = object.PositionsWorld[corner];
        for (const float64 component : {position.X, position.Y, position.Z})
        {
            if (inoutMesh.Positions.TryAdd(static_cast<float32>(component)) == false)
            {
                return Status::OutOfMemory;
            }
        }
        for (const float64 component : {normal.X, normal.Y, normal.Z})
        {
            if (inoutMesh.Normals.TryAdd(static_cast<float32>(component)) == false)
            {
                return Status::OutOfMemory;
            }
        }
    }
    for (usize i = 1; i + 1 < corners.size(); ++i)
    {
        for (const uint32 index : {first, first + static_cast<uint32>(i), first + static_cast<uint32>(i + 1)})
        {
            if (inoutMesh.Indices.TryAdd(index) == false)
            {
                return Status::OutOfMemory;
            }
        }
    }
    return Status::Ok;
}

[[nodiscard]] Status AddObject(const SceneSource& source, const SourceObject& object, SceneIr& inoutScene) noexcept
{
    IrMesh mesh;
    usize first = 0;
    for (const uint32 cornerCount : object.PolygonVertexCounts)
    {
        const Status added =
            AddPolygon(object, std::span<const uint32>(object.PolygonIndices.GetData() + first, cornerCount), mesh);
        if (added != Status::Ok)
        {
            return added;
        }
        first += cornerCount;
    }
    IrShape shape;
    shape.Mesh = static_cast<uint32>(inoutScene.Meshes.GetSize());
    shape.Material = static_cast<uint32>(object.Material);
    shape.SourceFile = 0;
    const SourceMaterial& material = source.Materials[object.Material];
    if (IsEmitting(material) == true || material.IsEmissionDisplayOnly == true)
    {
        // A required area light, like a pbrt AreaLightSource: the planner keeps its exact
        // radiance (Emission over its luminance, times EmissionScale) or fails the import.
        CopyRgb(material.EmittedRadiance, shape.Emission);
        shape.EmissionScale = ComputeRec709Luminance(shape.Emission);
        shape.IsEmissionTwoSided = material.IsEmissionTwoSided;
        shape.IsEmissionDisplayOnly = material.IsEmissionDisplayOnly;
        if (shape.IsEmissionDisplayOnly == false)
        {
            shape.AreaLight = inoutScene.Lights.Area;
            ++inoutScene.Lights.Area;
        }
    }
    if (inoutScene.Meshes.TryAdd(static_cast<IrMesh&&>(mesh)) == false ||
        inoutScene.WorldShapes.TryAdd(static_cast<uint32>(inoutScene.Shapes.GetSize())) == false ||
        inoutScene.Shapes.TryAdd(shape) == false)
    {
        return Status::OutOfMemory;
    }
    return Status::Ok;
}

/// Record the white-surface approximation the cooked format makes for emitters.
void ReportEmitterSurfaces(const SceneSource& source, DiagnosticLog& inoutLog) noexcept
{
    for (const SourceMaterial& material : source.Materials)
    {
        const bool isWhiteRough = material.Model == SourceMaterialModel::MetallicRoughness &&
                                  material.BaseColor == math::Vector3d{1.0, 1.0, 1.0} && material.Metallic == 0.0 &&
                                  material.Roughness == 1.0;
        if (IsEmitting(material) == true && material.IsEmissionDisplayOnly == false && isWhiteRough == false)
        {
            MessageBuilder message;
            message.Append("emitting material '")
                .Append(material.Name.GetView())
                .Append("' reflects as white rough metallic_roughness, as required LUSCN emitters do");
            (void)inoutLog.Add(DiagnosticSeverity::Warning, codes::MATERIAL_APPROXIMATED, {}, 0, message.GetView());
        }
    }
}
} // namespace

Status ReadScene(std::span<const uint8> entryBytes,
                 std::string_view entryName,
                 bool shouldDeferApertures,
                 SceneIr& outScene,
                 DiagnosticLog& inoutLog,
                 const Cancellation* cancelOrNull) noexcept
{
    SceneIr freshScene;
    outScene = static_cast<SceneIr&&>(freshScene);
    if (AddSourceFile(outScene, entryName, Hash(entryBytes)) == false)
    {
        return Status::OutOfMemory;
    }
    SceneSource source;
    SceneSourceError error;
    const SceneSourceStatus parsed = scene_source::ParseSceneSource(
        std::string_view(reinterpret_cast<const char*>(entryBytes.data()), entryBytes.size()),
        source,
        error);
    if (parsed == SceneSourceStatus::OutOfMemory)
    {
        return Status::OutOfMemory;
    }
    if (parsed != SceneSourceStatus::Success)
    {
        (void)inoutLog.Add(DiagnosticSeverity::Error,
                           parsed == SceneSourceStatus::Limit ? codes::LIMIT_EXCEEDED : codes::MALFORMED_INPUT,
                           entryName,
                           0,
                           error.Message.View());
        return Status::Invalid;
    }
    for (const SourceMaterial& material : source.Materials)
    {
        const Status added = AddMaterial(material, outScene);
        if (added != Status::Ok)
        {
            return added;
        }
    }
    for (const SourceObject& object : source.Objects)
    {
        if (IsCancelled(cancelOrNull) == true)
        {
            return Status::Cancelled;
        }
        if (shouldDeferApertures == true && object.Aperture.IsPresent == true)
        {
            MessageBuilder message;
            message.Append("aperture '")
                .Append(object.Name.GetView())
                .Append("' is left to the importing World, which generates it with an editable opening");
            (void)inoutLog.Add(DiagnosticSeverity::Info, codes::APERTURE_DEFERRED, entryName, 0, message.GetView());
            continue;
        }
        const Status added = AddObject(source, object, outScene);
        if (added != Status::Ok)
        {
            return added;
        }
    }
    for (const SourceLight& light : source.Lights)
    {
        const Status added = AddLight(light, outScene);
        if (added != Status::Ok)
        {
            return added;
        }
    }
    if (source.Camera.IsPresent == true)
    {
        outScene.Camera.IsPresent = true;
        outScene.Camera.Eye = source.Camera.EyeWorld;
        outScene.Camera.Target = source.Camera.TargetWorld;
        outScene.Camera.Up = source.Camera.UpWorld;
        outScene.Camera.VerticalFov = source.Camera.VerticalFovRadians;
        outScene.Camera.HasPhysicalSettings = source.Camera.HasPhysicalSettings;
        outScene.Camera.Physical = source.Camera.Physical;
    }
    ReportEmitterSurfaces(source, inoutLog);
    return Status::Ok;
}
} // namespace ludus::content::scene_cook::importers::ludus_scene
