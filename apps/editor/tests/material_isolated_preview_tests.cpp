// RW5 isolated material comparison preview: profile truthfulness, shape fallback, lighting/exposure provenance,
// and non-destructive World lighting extraction.

#include "internal/material_isolated_preview.h"
#include "internal/render_scene.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QRgb>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace format = ludus::content::scene_format;

namespace
{
QJsonObject MakeDiffuseCoating(float64 alpha, float64 eta, float64 thickness)
{
    return {
        {QStringLiteral("alpha"), alpha},
        {QStringLiteral("eta"), eta},
        {QStringLiteral("thickness"), thickness},
    };
}

QJsonObject MakeConductorCoating(float64 alpha, float64 eta, float64 thickness, float64 conductorAlpha)
{
    return {
        {QStringLiteral("alpha"), alpha},
        {QStringLiteral("eta"), eta},
        {QStringLiteral("thickness"), thickness},
        {QStringLiteral("conductor_alpha"), conductorAlpha},
        {QStringLiteral("conductor_eta"), QJsonArray{0.18, 0.42, 1.37}},
        {QStringLiteral("conductor_k"), QJsonArray{3.42, 2.34, 1.77}},
    };
}

IsolatedPreviewInput MakeBaseInput()
{
    IsolatedPreviewInput input;
    input.Model = format::MaterialModel::CoatedDiffuse;
    input.InheritedCoating = MakeDiffuseCoating(0.1, 1.5, 0.0);
    input.DraftCoating = MakeDiffuseCoating(0.1, 1.5, 0.0);
    input.BaseColorLinear = {0.45F, 0.25F, 0.12F};
    input.BaseRoughness = 0.5F;
    input.BaseMetallic = 0.0F;
    input.Shape = IsolatedPreviewShape::Sphere;
    input.Lighting = IsolatedPreviewLighting::WorldLighting;
    input.Profile = IsolatedPreviewProfile::ClearCoatTrial;
    input.ExposureMultiplier = 1.0F;
    input.ExposureLabel = QStringLiteral("Exposure: +0.0 EV (sRGB)");
    input.Extent = 96;

    input.WorldLighting.Lights.append(
    {
        .LightKind = IsolatedPreviewLight::Kind::Directional,
        .DirectionToLight = {0.3F, 0.5F, 0.81F},
        .RadianceRgb = {2.5F, 2.5F, 2.5F},
    });
    input.WorldLighting.DirectionalCount = 1;
    input.WorldLighting.HasWorldLights = true;
    input.WorldLighting.EnvironmentRgb = {0.15F, 0.15F, 0.15F};
    input.WorldLighting.HasWorldEnvironment = true;
    input.WorldLighting.Description = QStringLiteral("World lights: 1 directional");
    return input;
}

IsolatedPreviewMesh MakeUnitQuadMesh()
{
    IsolatedPreviewMesh mesh;
    mesh.Name = QStringLiteral("TestPanel");
    mesh.Positions = {
        {-0.6F, -0.6F, 0.0F},
        {0.6F, -0.6F, 0.0F},
        {0.6F, 0.6F, 0.0F},
        {-0.6F, 0.6F, 0.0F},
    };
    mesh.Normals = {
        {0.0F, 0.0F, 1.0F},
        {0.0F, 0.0F, 1.0F},
        {0.0F, 0.0F, 1.0F},
        {0.0F, 0.0F, 1.0F},
    };
    mesh.Indices = {0, 1, 2, 0, 2, 3};
    mesh.TriangleCount = 2;
    mesh.IsValid = true;
    return mesh;
}
} // namespace

TEST_CASE("RW5 ClearCoatTrial distinguishes alpha, IOR and thickness while Lit discloses its limit",
          "[editor][material][rw5]")
{
    IsolatedPreviewInput input = MakeBaseInput();
    IsolatedPreviewResult clearCoatSame;
    RenderIsolatedMaterialPreview(input, clearCoatSame);
    REQUIRE(clearCoatSame.HasValidDraft == true);
    CHECK(clearCoatSame.MeanAbsoluteDifference == 0.0);
    CHECK(clearCoatSame.ProfileLimitation.contains(QStringLiteral("internal inter-reflection walk")) == true);
    CHECK(clearCoatSame.IsNeutralRigUsed == false);

    // Changing only IOR and thickness visibly alters ClearCoatTrial.
    input.DraftCoating = MakeDiffuseCoating(0.1, 2.2, 0.6);
    IsolatedPreviewResult clearCoatChanged;
    RenderIsolatedMaterialPreview(input, clearCoatChanged);
    CHECK(clearCoatChanged.MeanAbsoluteDifference > 0.01);
    CHECK(clearCoatChanged.MaxChannelDifference > 0.05);

    // Lit uses a roughness-only approximation, so changing only IOR and thickness produces no difference.
    input.Profile = IsolatedPreviewProfile::Lit;
    IsolatedPreviewResult litResult;
    RenderIsolatedMaterialPreview(input, litResult);
    CHECK(litResult.MeanAbsoluteDifference == 0.0);
    CHECK(litResult.ProfileLimitation.contains(QStringLiteral("roughness-only approximation")) == true);

    // Changing alpha changes Lit as well.
    input.DraftCoating = MakeDiffuseCoating(0.6, 1.5, 0.0);
    IsolatedPreviewResult litAlphaChanged;
    RenderIsolatedMaterialPreview(input, litAlphaChanged);
    CHECK(litAlphaChanged.MeanAbsoluteDifference > 0.005);
}

TEST_CASE("RW5 isolated preview renders Sphere, Plane, SelectedMesh and falls back honestly", "[editor][material][rw5]")
{
    IsolatedPreviewInput input = MakeBaseInput();
    input.DraftCoating = MakeDiffuseCoating(0.4, 1.8, 0.2);

    input.Shape = IsolatedPreviewShape::Plane;
    IsolatedPreviewResult planeResult;
    RenderIsolatedMaterialPreview(input, planeResult);
    CHECK(planeResult.HasFallbackShape == false);
    CHECK(planeResult.ShapeLabel == QStringLiteral("Plane (isolated)"));
    CHECK(planeResult.InheritedImage.isNull() == false);
    CHECK(planeResult.DraftImage.isNull() == false);
    CHECK(planeResult.MeanAbsoluteDifference > 0.0);

    input.Shape = IsolatedPreviewShape::SelectedMesh;
    input.SelectedMesh = MakeUnitQuadMesh();
    IsolatedPreviewResult meshResult;
    RenderIsolatedMaterialPreview(input, meshResult);
    CHECK(meshResult.HasFallbackShape == false);
    CHECK(meshResult.ShapeLabel.contains(QStringLiteral("TestPanel")) == true);
    CHECK(meshResult.ShapeLabel.contains(QStringLiteral("2 triangles")) == true);
    CHECK(meshResult.MeanAbsoluteDifference > 0.0);

    // Unavailable mesh falls back to Sphere with the reason reported.
    input.SelectedMesh = {};
    input.SelectedMesh.UnavailableReason = QStringLiteral("mesh exceeds preview limit");
    IsolatedPreviewResult fallbackResult;
    RenderIsolatedMaterialPreview(input, fallbackResult);
    CHECK(fallbackResult.HasFallbackShape == true);
    CHECK(fallbackResult.ShapeLabel.contains(QStringLiteral("Sphere")) == true);
    CHECK(fallbackResult.ShapeLabel.contains(QStringLiteral("mesh exceeds preview limit")) == true);
}

TEST_CASE("RW5 isolated preview preserves empty-world neutral rig notice, conductor limits and invalid drafts",
          "[editor][material][rw5]")
{
    IsolatedPreviewInput input = MakeBaseInput();
    input.WorldLighting = {};
    IsolatedPreviewResult emptyWorldResult;
    RenderIsolatedMaterialPreview(input, emptyWorldResult);
    CHECK(emptyWorldResult.IsNeutralRigUsed == true);
    CHECK(emptyWorldResult.LightingLabel.contains(QStringLiteral("World unchanged")) == true);

    // Explicit neutral rig even when World lights exist.
    input = MakeBaseInput();
    input.Lighting = IsolatedPreviewLighting::NeutralRig;
    IsolatedPreviewResult neutralResult;
    RenderIsolatedMaterialPreview(input, neutralResult);
    CHECK(neutralResult.IsNeutralRigUsed == true);
    CHECK(neutralResult.LightingLabel.contains(QStringLiteral("World lights unchanged")) == true);

    // Invalid draft retains the last valid appearance without failing.
    input = MakeBaseInput();
    input.DraftCoating = MakeDiffuseCoating(0.0, 1.5, 0.0);
    IsolatedPreviewResult invalidResult;
    RenderIsolatedMaterialPreview(input, invalidResult);
    CHECK(invalidResult.HasValidDraft == false);
    CHECK(invalidResult.MeanAbsoluteDifference == 0.0);

    // Exposure scales brightness predictably.
    input = MakeBaseInput();
    input.ExposureMultiplier = 0.25F;
    input.ExposureLabel = QStringLiteral("Exposure: -2.0 EV (sRGB)");
    IsolatedPreviewResult darkResult;
    RenderIsolatedMaterialPreview(input, darkResult);
    input.ExposureMultiplier = 4.0F;
    input.ExposureLabel = QStringLiteral("Exposure: +2.0 EV (sRGB)");
    IsolatedPreviewResult brightResult;
    RenderIsolatedMaterialPreview(input, brightResult);
    const QRgb darkCenter = darkResult.DraftImage.pixel(input.Extent / 2, input.Extent / 2);
    const QRgb brightCenter = brightResult.DraftImage.pixel(input.Extent / 2, input.Extent / 2);
    CHECK(qRed(brightCenter) > qRed(darkCenter));
    CHECK(brightResult.ExposureLabel == QStringLiteral("Exposure: +2.0 EV (sRGB)"));

    // CoatedConductor uses the metallic approximation profile and discloses the fixed-dimension limit.
    IsolatedPreviewInput conductorInput = MakeBaseInput();
    conductorInput.Model = format::MaterialModel::CoatedConductor;
    conductorInput.Profile = GetDefaultIsolatedPreviewProfile(conductorInput.Model);
    conductorInput.InheritedCoating = MakeConductorCoating(0.05, 1.5, 0.0, 0.09);
    conductorInput.DraftCoating = MakeConductorCoating(0.05, 1.5, 0.0, 0.35);
    IsolatedPreviewResult conductorResult;
    RenderIsolatedMaterialPreview(conductorInput, conductorResult);
    CHECK(conductorInput.Profile == IsolatedPreviewProfile::CoatedConductorRaster);
    CHECK(conductorResult.ProfileLimitation.contains(QStringLiteral("Fixed-dimension reference profiles")) == true);
    CHECK(conductorResult.MeanAbsoluteDifference > 0.0);
}

TEST_CASE("RW5 ExtractIsolatedPreviewLighting reads authored lights read-only", "[editor][material][rw5]")
{
    RenderScene scene;
    scene.AuthoredLights.Count = 1;
    scene.AuthoredLights.Lights[0].Kind = ludus::graphics::renderer::LightKind::Directional;
    scene.AuthoredLights.Lights[0].Direction = {0.0F, -1.0F, -1.0F};
    scene.AuthoredLights.Lights[0].Color = {1.0F, 0.9F, 0.8F};
    scene.AuthoredLights.Lights[0].Intensity = 3.0F;
    SharedPtr<ludus::resources::SceneDefinition> definition;
    REQUIRE(TryMakeShared<ludus::resources::SceneDefinition>(GetSystemAllocationDomain(), definition) ==
            OwnershipStatus::Ok);
    definition->Environment.Rgb = {0.2F, 0.25F, 0.3F};
    scene.Definition = definition;

    const IsolatedPreviewLightingSummary summary = ExtractIsolatedPreviewLighting(scene);
    CHECK(summary.HasWorldLights == true);
    CHECK(summary.HasWorldEnvironment == true);
    CHECK(summary.DirectionalCount == 1);
    CHECK(summary.PointCount == 0);
    CHECK(summary.SpotCount == 0);
    CHECK(summary.Description.contains(QStringLiteral("1 directional")) == true);
    CHECK(scene.AuthoredLights.Count == 1);
}
