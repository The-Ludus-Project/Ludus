// Opt-in benchmark of a supplied World with a clustered raster graph.
// Thanks to Joshua Barczak, "Comments on Future Directions for Compute in Graphics", The Burning Basis Vector
// (2017), "Visibility Buffers and Shading", https://www.joshbarczak.com/blog/?p=1317, for motivating a matched
// clustered-forward control before testing an opaque visibility resolve.
#include "../../../tests/sdk_consumer/rain_world/rain_route.h"
#include "internal/controller.h"
#include "internal/level_workspace.h"
#include "internal/material_inspection.h"
#include "internal/offscreen_frame_reader.h"
#include "internal/playable_world.h"
#include "internal/project_store.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/viewport_device_description.h"
#include "internal/world_workspace.h"
#include "renderer_composite.h"
#include "scene_fixture.h"
#include "viewport_fixture.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <QAction>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace
{
QJsonObject DescribeStatistics(const profiling::GpuPassStatistics& counts)
{
    const auto encode = [](bool hasCount, uint64 count) {
        return hasCount == true ? QJsonValue(static_cast<qint64>(count)) : QJsonValue(QJsonValue::Null);
    };
    return {{QStringLiteral("vertex_invocations"), encode(counts.HasVertexInvocations, counts.VertexInvocations)},
            {QStringLiteral("fragment_invocations"), encode(counts.HasFragmentInvocations, counts.FragmentInvocations)},
            {QStringLiteral("passing_samples"), encode(counts.HasPassingSamples, counts.PassingSamples)}};
}

void OpenFixtureWorld(const QDir& project, const QString& worldPath, WorldWorkspace& inoutWorkspace)
{
    ProjectStore projects;
    REQUIRE(projects.Load(project.filePath(QStringLiteral("ludus.project.json"))).Ok() == true);
    inoutWorkspace.SetProject(project.absolutePath(), 1);
    QString problem;
    const QMetaObject::Connection connection =
        QObject::connect(&inoutWorkspace,
                         &WorldWorkspace::OpenProblemChanged,
                         [&problem](const QString&, const QString& message) { problem = message; });
    const bool isOpen = inoutWorkspace.Open(project.filePath(worldPath));
    QObject::disconnect(connection);
    INFO(problem.toStdString());
    REQUIRE(isOpen == true);
    constexpr int32 START_VIEW_TIMEOUT_MILLISECONDS = 20000;
    QElapsedTimer wait;
    wait.start();
    while (inoutWorkspace.GetRenderPreview().HasStartView() == false &&
           wait.elapsed() < START_VIEW_TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(1);
    }
    const LevelWorkspace* levelOrNull = inoutWorkspace.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    INFO(levelOrNull->StatusText().toStdString());
    REQUIRE(inoutWorkspace.GetRenderPreview().GoToStartView() == true);
}

// About the 1.7 Mpx editor viewport of the reported Staircase2 capture.
constexpr uint32 BENCHMARK_WIDTH = 1600;
constexpr uint32 BENCHMARK_HEIGHT = 1080;
constexpr uint32 WARMUP_FRAMES = 3;
constexpr uint32 MEASURED_FRAMES = 20;
/// Most frames spent drawing mesh-light shadow faces before the measured frames; they are timed separately.
constexpr uint32 MAX_SHADOW_FILL_FRAMES = 4096;
constexpr int32 PREPARATION_TIMEOUT_MILLISECONDS = 120000;
/// Alternating material comparison blocks: each block measures the
/// control and then the World as authored, so GPU clock drift affects both alike.
constexpr uint32 MATERIAL_CONTROL_BLOCKS = 8;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1000000;

/// Count the layers offered to the depth test for the canonical, disconnected hair ribbons.
template <typename CaptureRibbon>
QJsonObject
MeasureHairOverdraw(const RenderGraphExtraction& extraction, qsizetype hairMaterial, CaptureRibbon captureRibbon)
{
    const renderer::RenderGraphItem* hairItemOrNull = nullptr;
    for (const renderer::RenderGraphItem& item : extraction.Items)
    {
        REQUIRE(item.MaterialOverrides.GetSize() == 1);
        if (item.MaterialOverrides[0] == static_cast<uint32>(hairMaterial))
        {
            REQUIRE(hairItemOrNull == nullptr);
            hairItemOrNull = &item;
        }
    }
    REQUIRE(hairItemOrNull != nullptr);
    renderer::RenderGraphItem item = *hairItemOrNull;
    renderer::RenderGraphMesh mesh = extraction.Meshes.at(item.MeshIndex);
    REQUIRE(mesh.MaterialSlots.IsEmpty() == true);
    const uint32 materialSlot = 0;
    item.MeshIndex = 0;
    item.MaterialOverrides = {&materialSlot, 1};
    mesh.MaterialBindings = {&materialSlot, 1};

    // The glTF fixture builds contiguous strips with independent vertex indices. Verify each partition
    // before using that layout so an importer or fixture change can't silently mix ribbons.
    constexpr usize RIBBONS = 44;
    constexpr usize INDICES_PER_RIBBON = 216;
    constexpr usize PIXEL_COUNT = static_cast<usize>(BENCHMARK_WIDTH) * BENCHMARK_HEIGHT;
    REQUIRE(mesh.Geometry.IndexCount == RIBBONS * INDICES_PER_RIBBON);
    const uint32* indices = mesh.Geometry.Indices;
    REQUIRE(indices != nullptr);
    QVector<usize> ribbonOfVertex(static_cast<qsizetype>(mesh.Geometry.VertexCount), RIBBONS);
    for (usize index = 0; index < mesh.Geometry.IndexCount; ++index)
    {
        REQUIRE(indices[index] < mesh.Geometry.VertexCount);
        usize& ribbon = ribbonOfVertex[indices[index]];
        const usize expectedRibbon = index / INDICES_PER_RIBBON;
        REQUIRE((ribbon == RIBBONS || ribbon == expectedRibbon));
        ribbon = expectedRibbon;
    }
    mesh.Geometry.IndexCount = INDICES_PER_RIBBON;

    // An emissive white ribbon marks every accepted sample without depending on the light or the lobe.
    // Its texture, UVs and cutoff still go through the real forward coverage shader.
    renderer::SceneShaderMaterial mask = extraction.Materials[hairMaterial];
    REQUIRE(mask.IsAlphaMasked == true);
    mask.BaseColor = {};
    mask.Emission = {1, 1, 1};
    mask.IsEmissionTwoSided = true;
    mask.ShouldRegisterRasterMeshLight = false;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&mask, 1};
    const auto measure = [&]() {
        QVector<uint8> layers(static_cast<qsizetype>(PIXEL_COUNT), 0);
        for (usize ribbon = 0; ribbon < RIBBONS; ++ribbon)
        {
            mesh.Geometry.Indices = indices + ribbon * INDICES_PER_RIBBON;
            const QImage image = captureRibbon(mesh, item, inputs).convertToFormat(QImage::Format_RGBA8888);
            REQUIRE(image.width() == static_cast<int32>(BENCHMARK_WIDTH));
            REQUIRE(image.height() == static_cast<int32>(BENCHMARK_HEIGHT));
            constexpr usize CHANNELS = 4;
            for (uint32 y = 0; y < BENCHMARK_HEIGHT; ++y)
            {
                const uint8* rowOrNull = image.constScanLine(static_cast<int32>(y));
                REQUIRE(rowOrNull != nullptr);
                for (uint32 x = 0; x < BENCHMARK_WIDTH; ++x)
                {
                    if (rowOrNull[x * CHANNELS] != 0)
                    {
                        ++layers[static_cast<qsizetype>(y * BENCHMARK_WIDTH + x)];
                    }
                }
            }
        }
        return layers;
    };
    const QVector<uint8> authored = measure();
    mask.Scattering = {};
    const QVector<uint8> control = measure();
    const bool hasMatchingCoverage = authored == control;
    REQUIRE(hasMatchingCoverage == true);

    qsizetype samples = 0;
    qsizetype footprint = 0;
    qsizetype overlapping = 0;
    for (const uint8 count : authored)
    {
        samples += count;
        footprint += count > 0 ? 1 : 0;
        overlapping += count > 1 ? 1 : 0;
    }
    REQUIRE(footprint > 0);
    REQUIRE(overlapping > 0);
    return {
        {QStringLiteral("ribbon_samples"), samples},
        {QStringLiteral("footprint_pixels"), footprint},
        {QStringLiteral("overlapping_pixels"), overlapping},
        {QStringLiteral("samples_per_covered_pixel"), static_cast<float64>(samples) / static_cast<float64>(footprint)}};
}
} // namespace

TEST_CASE("The eyeball comparison World loads three matched material variants", "[editor][world][eye]")
{
    namespace format = ludus::content::scene_format;
    const QDir project(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/materials/eyeball-comparison"));
    WorldWorkspace workspace;
    OpenFixtureWorld(project, QStringLiteral("authoring/eyeball-comparison.world.json"), workspace);
    RenderPreview& viewport = workspace.GetRenderPreview();
    PreviewStartView camera;
    REQUIRE(viewport.TryDescribeStartView(camera) == true);
    const RenderScene& scene = viewport.Scene();
    constexpr qsizetype VARIANT_COUNT = 3;
    REQUIRE(scene.Objects.size() == VARIANT_COUNT);
    REQUIRE(scene.Definition != nullptr);
    CHECK(scene.Definition->Lights.GetSize() == 2);
    const PreviewObject& control = scene.Objects[0];
    const PreviewObject& unitIndex = scene.Objects[1];
    const PreviewObject& defaultIndex = scene.Objects[2];
    CHECK(control.Transform.Translation.X < unitIndex.Transform.Translation.X);
    CHECK(unitIndex.Transform.Translation.X < defaultIndex.Transform.Translation.X);
    const ludus::resources::SceneMaterial* controlMaterialOrNull = GetSceneObjectMaterialOrNull(scene, control.Id);
    REQUIRE(controlMaterialOrNull != nullptr);
    REQUIRE(controlMaterialOrNull->Texture != format::NO_TEXTURE);
    CHECK(controlMaterialOrNull->Scattering.Model == format::MaterialModel::MetallicRoughness);
    for (const PreviewObject* eye : {&unitIndex, &defaultIndex})
    {
        CHECK(eye->Mesh == control.Mesh);
        const ludus::resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(scene, eye->Id);
        REQUIRE(materialOrNull != nullptr);
        CHECK(materialOrNull->Texture == controlMaterialOrNull->Texture);
        REQUIRE(materialOrNull->Scattering.Model == format::MaterialModel::Eye);
        format::EyeParameters expected;
        expected.CorneaIndex = eye == &unitIndex ? 1 : format::DEFAULT_CORNEA_INDEX;
        CHECK(format::GetEyeParameters(materialOrNull->Scattering) == expected);
    }
    constexpr float32 VIEW_ANGLE_DEGREES = 35;
    const float32 expectedCosine = math::Cos(math::DegreesToRadians(VIEW_ANGLE_DEGREES));
    const math::Vector3 cameraWorld{static_cast<float32>(camera.EyeWorld.X),
                                    static_cast<float32>(camera.EyeWorld.Y),
                                    static_cast<float32>(camera.EyeWorld.Z)};
    for (const PreviewObject& eye : scene.Objects)
    {
        math::Vector3 toCameraWorld;
        REQUIRE(math::TryNormalize(cameraWorld - eye.Transform.Translation, toCameraWorld) ==
                math::MathStatus::Success);
        CHECK(math::Dot(toCameraWorld, eye.Transform.Columns[2]) == Catch::Approx(expectedCosine));
    }
}

TEST_CASE("The MakeHuman World opens with skin, masked hair and two typed eyes", "[editor][world][eye]")
{
    namespace format = ludus::content::scene_format;
    namespace resources = ludus::resources;
    const QDir project(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/characters/makehuman-head"));
    WorldWorkspace workspace;
    OpenFixtureWorld(project, QStringLiteral("authoring/makehuman-head.world.json"), workspace);
    const RenderScene& scene = workspace.GetRenderPreview().Scene();
    constexpr qsizetype SLOT_COUNT = 4;
    REQUIRE(scene.Objects.size() == SLOT_COUNT);
    REQUIRE(scene.Definition != nullptr);
    CHECK(scene.Definition->Lights.GetSize() == 2);
    bool hasSkin = false;
    bool hasHair = false;
    int32 leftMesh = -1;
    int32 rightMesh = -1;
    for (const PreviewObject& object : scene.Objects)
    {
        const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(scene, object.Id);
        REQUIRE(materialOrNull != nullptr);
        CHECK(materialOrNull->Texture != format::NO_TEXTURE);
        if (object.Name == QStringLiteral("Skin"))
        {
            hasSkin = materialOrNull->Scattering.Model == format::MaterialModel::Skin;
        }
        else if (object.Name == QStringLiteral("Hair"))
        {
            hasHair = materialOrNull->Scattering.Model == format::MaterialModel::HairCard;
            CHECK(materialOrNull->IsAlphaMasked == true);
            CHECK(materialOrNull->SurfaceTexture != format::NO_TEXTURE);
        }
        else
        {
            REQUIRE(materialOrNull->Scattering.Model == format::MaterialModel::Eye);
            CHECK(format::GetEyeParameters(materialOrNull->Scattering) == format::EyeParameters{});
            if (object.Name == QStringLiteral("Eye left"))
            {
                leftMesh = object.Mesh;
            }
            else
            {
                REQUIRE(object.Name == QStringLiteral("Eye right"));
                rightMesh = object.Mesh;
            }
        }
    }
    CHECK(hasSkin == true);
    CHECK(hasHair == true);
    CHECK(leftMesh >= 0);
    CHECK(rightMesh >= 0);
    CHECK(leftMesh != rightMesh);
}

namespace
{
/// The resolved material of one generated-human slot, with digests of the texels World draws.
struct HumanSlotView final
{
    QString MaterialName;
    ludus::content::scene_format::MaterialScattering Scattering;
    math::Vector3 Reflectance;
    float32 Roughness = 0;
    /// World-space bounds in metres. The importer bakes node offsets into the mesh.
    math::Vector3 Minimum;
    math::Vector3 Maximum;
    /// First texel of the colour texture, decoded to linear.
    math::Vector3 FirstColor;
    /// Whether every texel of the colour texture has the same colour, as an imported colour factor does.
    bool HasUniformColor = true;
    /// SHA-256 of the RGB bytes of the sRGB colour texture; empty without one.
    QString Color;
    /// SHA-256 of the RGBA bytes of the sRGB colour texture; empty without one.
    QString Strands;
    /// SHA-256 of the packed linear normal and roughness map; empty without one.
    QString Surface;
    bool IsAlphaMasked = false;
    float32 AlphaCutoff = 0;
};

/// The strand maps run from root to tip along increasing V, a quarter turn from the tangent.
constexpr float32 STRAND_DIRECTION_DEGREES = 90;

QString DigestTexture(const ludus::resources::SceneTexture& texture, bool shouldKeepAlpha)
{
    constexpr usize RGBA_CHANNELS = 4;
    QByteArray bytes;
    for (usize i = 0; i < texture.Pixels.GetSize(); ++i)
    {
        if (shouldKeepAlpha == true || i % RGBA_CHANNELS != RGBA_CHANNELS - 1)
        {
            bytes.append(static_cast<char>(texture.Pixels[i]));
        }
    }
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QHash<QString, HumanSlotView> DescribeHumanSlots(const RenderScene& scene)
{
    namespace format = ludus::content::scene_format;
    QHash<QString, HumanSlotView> slots;
    REQUIRE(scene.Definition != nullptr);
    for (const PreviewObject& object : scene.Objects)
    {
        const ludus::resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(scene, object.Id);
        REQUIRE(materialOrNull != nullptr);
        HumanSlotView view
        {
            .MaterialName = QString::fromUtf8(materialOrNull->Name.View()),
            .Scattering = materialOrNull->Scattering,
            .Reflectance = materialOrNull->Reflectance,
            .Roughness = materialOrNull->Roughness,
            .Minimum = {},
            .Maximum = {},
            .FirstColor = {},
            .Color = {},
            .Strands = {},
            .Surface = {},
            .IsAlphaMasked = materialOrNull->IsAlphaMasked,
            .AlphaCutoff = materialOrNull->AlphaCutoff,
        };
        // An imported object's mesh indexes the cooked definition; the preview mesh carries no geometry.
        const ludus::resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(object.Mesh)];
        REQUIRE(mesh.Positions.IsEmpty() == false);
        view.Minimum = math::TransformPoint(object.Transform, mesh.Positions[0]);
        view.Maximum = view.Minimum;
        for (const math::Vector3& positionMesh : mesh.Positions)
        {
            const math::Vector3 positionWorld = math::TransformPoint(object.Transform, positionMesh);
            view.Minimum.X = math::Min(view.Minimum.X, positionWorld.X);
            view.Minimum.Y = math::Min(view.Minimum.Y, positionWorld.Y);
            view.Minimum.Z = math::Min(view.Minimum.Z, positionWorld.Z);
            view.Maximum.X = math::Max(view.Maximum.X, positionWorld.X);
            view.Maximum.Y = math::Max(view.Maximum.Y, positionWorld.Y);
            view.Maximum.Z = math::Max(view.Maximum.Z, positionWorld.Z);
        }
        if (materialOrNull->Texture != format::NO_TEXTURE)
        {
            const ludus::resources::SceneTexture& texture = scene.Definition->Textures[materialOrNull->Texture];
            CHECK(texture.IsLinear == false);
            view.Color = DigestTexture(texture, false);
            view.Strands = DigestTexture(texture, true);
            const auto decode = [&texture](usize channel) {
                constexpr float32 BYTE_RANGE = 255;
                return math::DecodeSrgb(static_cast<float32>(texture.Pixels[channel]) / BYTE_RANGE);
            };
            view.FirstColor = {decode(0), decode(1), decode(2)};
            constexpr usize RGBA_CHANNELS = 4;
            for (usize i = 0; i < texture.Pixels.GetSize() && view.HasUniformColor == true; ++i)
            {
                view.HasUniformColor = texture.Pixels[i] == texture.Pixels[i % RGBA_CHANNELS];
            }
        }
        if (materialOrNull->SurfaceTexture != format::NO_TEXTURE)
        {
            const ludus::resources::SceneTexture& texture = scene.Definition->Textures[materialOrNull->SurfaceTexture];
            CHECK(texture.IsLinear == true);
            view.Surface = DigestTexture(texture, true);
        }
        slots.insert(object.Name, view);
    }
    return slots;
}

/// The hair regions a record exports: every one that is not explicitly excluded.
QList<QJsonObject> ListHairRegions(const QJsonObject& record)
{
    QList<QJsonObject> regions;
    for (const QJsonValue value :
         record.value(QStringLiteral("hair")).toObject().value(QStringLiteral("regions")).toArray())
    {
        const QJsonObject region = value.toObject();
        if (region.value(QStringLiteral("excluded")).toBool() == false)
        {
            regions.append(region);
        }
    }
    return regions;
}

/// Check that World draws each hair part with its recorded strands, dye, mask and strand direction.
void CheckHairSlots(const QHash<QString, HumanSlotView>& slots, const QJsonObject& record)
{
    namespace format = ludus::content::scene_format;
    const QJsonObject hair = record.value(QStringLiteral("hair")).toObject();
    const HumanSlotView skin = slots.value(QStringLiteral("Skin"));
    for (const QJsonObject& region : ListHairRegions(record))
    {
        const QString name = region.value(QStringLiteral("slot")).toString();
        INFO(name.toStdString());
        REQUIRE(slots.contains(name) == true);
        const HumanSlotView view = slots.value(name);
        CHECK(view.MaterialName == name);
        REQUIRE(view.Scattering.Model == format::MaterialModel::HairCard);
        CHECK(format::GetHairCardParameters(view.Scattering).StrandDirectionDegrees == STRAND_DIRECTION_DEGREES);
        CHECK(view.IsAlphaMasked == true);
        CHECK(view.AlphaCutoff == static_cast<float32>(hair.value(QStringLiteral("alphaCutoff")).toDouble()));
        CHECK(view.Strands == hair.value(QStringLiteral("strandsSha256")).toString());
        const QJsonArray dye = region.value(QStringLiteral("baseColor")).toArray();
        CHECK(view.Reflectance.X == static_cast<float32>(dye.at(0).toDouble()));
        CHECK(view.Reflectance.Y == static_cast<float32>(dye.at(1).toDouble()));
        CHECK(view.Reflectance.Z == static_cast<float32>(dye.at(2).toDouble()));
        CHECK(view.Roughness == static_cast<float32>(region.value(QStringLiteral("roughness")).toDouble()));
        // Each part stays on the head: above the shoulders and within its outline limit of the skin's bounds.
        constexpr float32 NECK_METRES = 1.4F;
        const float32 reach = static_cast<float32>(
            region.value(QStringLiteral("limits")).toObject().value(QStringLiteral("silhouetteMetres")).toDouble());
        CHECK(view.Minimum.Y > NECK_METRES);
        CHECK(view.Maximum.Y < skin.Maximum.Y + reach);
        CHECK(view.Maximum.Z < skin.Maximum.Z + reach);
    }
}

void CheckHumanSlots(const QHash<QString, HumanSlotView>& slots, const QJsonObject& record)
{
    namespace format = ludus::content::scene_format;
    const QJsonArray recorded = record.value(QStringLiteral("slots")).toArray();
    REQUIRE(slots.size() == recorded.size() + ListHairRegions(record).size());
    CheckHairSlots(slots, record);
    for (const QJsonValue value : recorded)
    {
        const QJsonObject slot = value.toObject();
        const QString name = slot.value(QStringLiteral("slot")).toString();
        INFO(name.toStdString());
        REQUIRE(slots.contains(name) == true);
        const HumanSlotView view = slots.value(name);
        CHECK(view.MaterialName == name);
        CHECK(view.Surface.isEmpty() == (slot.contains(QStringLiteral("normalSha256")) == false));
        const QJsonArray color = slot.value(QStringLiteral("baseColor")).toArray();
        if (slot.contains(QStringLiteral("colorSha256")) == true)
        {
            // The texels World resolves are the texels the cook accepted, byte for byte.
            CHECK(view.Color == slot.value(QStringLiteral("colorSha256")).toString());
            CHECK(view.HasUniformColor == false);
            CHECK(view.Reflectance.X == static_cast<float32>(color.at(0).toDouble()));
            CHECK(view.Reflectance.Y == static_cast<float32>(color.at(1).toDouble()));
            CHECK(view.Reflectance.Z == static_cast<float32>(color.at(2).toDouble()));
        }
        else
        {
            // The importer stores a colour factor as a uniform sRGB texture: exact to one 8-bit step.
            constexpr float64 SRGB_STEP = 0.01;
            CHECK(view.HasUniformColor == true);
            CHECK(view.Reflectance.X * view.FirstColor.X == Catch::Approx(color.at(0).toDouble()).margin(SRGB_STEP));
            CHECK(view.Reflectance.Y * view.FirstColor.Y == Catch::Approx(color.at(1).toDouble()).margin(SRGB_STEP));
            CHECK(view.Reflectance.Z * view.FirstColor.Z == Catch::Approx(color.at(2).toDouble()).margin(SRGB_STEP));
        }
        CHECK(view.Roughness == static_cast<float32>(slot.value(QStringLiteral("roughness")).toDouble()));
        const QJsonArray distance = slot.value(QStringLiteral("scatteringDistanceMetres")).toArray();
        if (name == QStringLiteral("Skin"))
        {
            // The inspector edits millimetres, so a stored distance may differ in its last bit.
            constexpr float64 FIELD_ROUNDING = 1.0e-6;
            CHECK(view.Scattering.Model == format::MaterialModel::Skin);
            CHECK(view.Scattering.K[0] == Catch::Approx(distance.at(0).toDouble()).epsilon(FIELD_ROUNDING));
            CHECK(view.Scattering.K[1] == Catch::Approx(distance.at(1).toDouble()).epsilon(FIELD_ROUNDING));
            CHECK(view.Scattering.K[2] == Catch::Approx(distance.at(2).toDouble()).epsilon(FIELD_ROUNDING));
        }
        else if (name.startsWith(QStringLiteral("Eye")) == true)
        {
            REQUIRE(view.Scattering.Model == format::MaterialModel::Eye);
            const QJsonObject eye = record.value(QStringLiteral("eye")).toObject();
            const format::EyeParameters expected
            {
                .CorneaIndex = static_cast<float32>(eye.value(QStringLiteral("corneaIndex")).toDouble()),
                .IrisRadius = static_cast<float32>(eye.value(QStringLiteral("irisRadius")).toDouble()),
                .LimbusRadius = static_cast<float32>(eye.value(QStringLiteral("limbusRadius")).toDouble()),
                .IrisDepth = static_cast<float32>(eye.value(QStringLiteral("irisDepth")).toDouble()),
                .Wetness = static_cast<float32>(eye.value(QStringLiteral("wetness")).toDouble()),
            };
            CHECK(format::GetEyeParameters(view.Scattering) == expected);
        }
        else
        {
            CHECK(view.Scattering.Model == format::MaterialModel::MetallicRoughness);
        }
    }
    // Real scale in metres: a 1.76 m adult on the ground, with 24 mm eyes 1.65 m above it.
    const HumanSlotView skin = slots.value(QStringLiteral("Skin"));
    CHECK(skin.Minimum.Y == Catch::Approx(0).margin(0.001));
    CHECK(skin.Maximum.Y == Catch::Approx(1.76).margin(0.001));
    // The person's left eye is on +X.
    const HumanSlotView left = slots.value(QStringLiteral("Eye left"));
    const HumanSlotView right = slots.value(QStringLiteral("Eye right"));
    CHECK(left.Minimum.X > 0);
    CHECK(right.Maximum.X < 0);
    for (const HumanSlotView& eye : {left, right})
    {
        CHECK(eye.Maximum.Y - eye.Minimum.Y == Catch::Approx(0.024).margin(0.001));
        CHECK((eye.Maximum.Y + eye.Minimum.Y) / 2 == Catch::Approx(1.65).margin(0.001));
    }
    CHECK(slots.value(QStringLiteral("Eye left")).Color != slots.value(QStringLiteral("Eye right")).Color);
}
} // namespace

TEST_CASE("Generated humans keep their slots and texture digests after save and reload", "[editor][world][human]")
{
    const QString name = GENERATE(QStringLiteral("generated-human"), QStringLiteral("generated-human-hair"));
    INFO(name.toStdString());
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    // The Editor refuses a World behind a symbolic link, which the macOS temporary directory is.
    const QDir project(QFileInfo(directory.path()).canonicalFilePath());
    const QString source = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/characters/") + name;
    REQUIRE(tests::CopyTree(source, project.absolutePath()) == true);
    const QString world = QStringLiteral("authoring/") + name + QStringLiteral(".world.json");
    const QJsonObject record =
        QJsonDocument::fromJson(tests::ReadTestFile(project.filePath(QStringLiteral("art/appearance.json")))).object();
    QHash<QString, HumanSlotView> authored;
    {
        WorldWorkspace workspace;
        OpenFixtureWorld(project, world, workspace);
        const RenderScene& scene = workspace.GetRenderPreview().Scene();
        constexpr usize PORTRAIT_LIGHTS = 3;
        REQUIRE(scene.Definition != nullptr);
        CHECK(scene.Definition->Lights.GetSize() == PORTRAIT_LIGHTS);
        authored = DescribeHumanSlots(scene);
        CheckHumanSlots(authored, record);
        constexpr int32 SAVE_TIMEOUT_MILLISECONDS = 20000;
        REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, SAVE_TIMEOUT_MILLISECONDS) ==
                true);
        REQUIRE(workspace.Save() == true);
        REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.IsSavePending() == false; },
                                SAVE_TIMEOUT_MILLISECONDS) == true);
        CHECK(workspace.Dirty() == false);
    }
    WorldWorkspace reopened;
    OpenFixtureWorld(project, world, reopened);
    const QHash<QString, HumanSlotView> reloaded = DescribeHumanSlots(reopened.GetRenderPreview().Scene());
    CheckHumanSlots(reloaded, record);
    for (const QString& slot : authored.keys())
    {
        INFO(slot.toStdString());
        CHECK(reloaded.value(slot).Strands == authored.value(slot).Strands);
        CHECK(reloaded.value(slot).Surface == authored.value(slot).Surface);
        CHECK(reloaded.value(slot).Minimum == authored.value(slot).Minimum);
        CHECK(reloaded.value(slot).Maximum == authored.value(slot).Maximum);
    }
}

namespace
{
/// Wait until an import, cook or save has finished, on a loaded machine as well.
void WaitForWorld(const WorldWorkspace& workspace)
{
    constexpr int32 WORLD_TIMEOUT_MILLISECONDS = 120000;
    REQUIRE(QTest::qWaitFor([&workspace]() { return workspace.CanSave() == true; }, WORLD_TIMEOUT_MILLISECONDS) ==
            true);
}

/// Select a slot by its name and choose its Make Skin, Make Eye or Make Hair Card action.
void AssignMaterialModel(const QString& slot, WorldWorkspace& inoutWorkspace, const QString& action)
{
    INFO(slot.toStdString());
    QString id;
    for (const PreviewObject& object : inoutWorkspace.GetRenderPreview().Scene().Objects)
    {
        id = object.Name == slot ? object.Id : id;
    }
    REQUIRE(inoutWorkspace.SelectEntity(id) == true);
    QAction* assignOrNull = inoutWorkspace.findChild<QAction*>(action);
    REQUIRE(assignOrNull != nullptr);
    REQUIRE(assignOrNull->isEnabled() == true);
    assignOrNull->trigger();
    WaitForWorld(inoutWorkspace);
}

/// Type a value into an inspector field of the selected slot.
void TypeField(const QString& key, float64 value, WorldWorkspace& inoutWorkspace)
{
    INFO(key.toStdString());
    QLineEdit* fieldOrNull = inoutWorkspace.window()->findChild<QLineEdit*>(QStringLiteral("worldField:") + key);
    REQUIRE(fieldOrNull != nullptr);
    fieldOrNull->setFocus();
    fieldOrNull->selectAll();
    QTest::keyClicks(fieldOrNull, QString::number(value));
}
} // namespace

// Rebuild the committed World from an export:
//   ludus_export_human tests/scenes/characters/neutral-human faces/a.json appearances/marked.json <project>/art
// adding --hair hairstyles/cropped-beard.json for generated-human-hair. Then run this case with
// LUDUS_HUMAN_PROJECT=<project>, a directory that holds only that export and the fixture's ludus.project.json. It
// imports the export, then uses Make Skin, Make Eye and Make Hair Card as the guide describes. Commit authoring, assets
// without .scene-writer.lock, and from art the record and the license.
TEST_CASE("Supplied human export becomes a portrait World", "[.generated-human-fixture]")
{
    const QDir project(qEnvironmentVariable("LUDUS_HUMAN_PROJECT"));
    if (qEnvironmentVariableIsSet("LUDUS_HUMAN_PROJECT") == false)
    {
        SKIP("Set LUDUS_HUMAN_PROJECT to the fixture directory.");
    }
    const QDir source(project.filePath(QStringLiteral("art")));
    REQUIRE(project.mkpath(QStringLiteral("authoring")) == true);
    const QJsonObject record =
        QJsonDocument::fromJson(tests::ReadTestFile(source.filePath(QStringLiteral("appearance.json")))).object();
    const QString levelName = record.contains(QStringLiteral("hair")) == true
                                  ? QStringLiteral("authoring/generated-human-hair.lulevel")
                                  : QStringLiteral("authoring/generated-human.lulevel");
    // The import names its source relative to the project, so that the committed fixture holds no machine path.
    const QString level = project.filePath(levelName);
    QString error;
    const bool isImported = tests::PrepareImportedLevel(project.absolutePath(),
                                                        levelName,
                                                        source.absolutePath(),
                                                        error,
                                                        "human.gltf",
                                                        "art/human.gltf");
    INFO(error.toStdString());
    REQUIRE(isImported == true);
    ToolingPaths tools;
    tools.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    WorldWorkspace workspace(tools, nullptr);
    workspace.SetProject(project.absolutePath(), 1);
    // Opening a level converts it to the World beside it.
    REQUIRE(workspace.Open(level) == true);
    WaitForWorld(workspace);
    const QJsonObject skin = record.value(QStringLiteral("slots")).toArray().at(0).toObject();
    const QJsonArray distance = skin.value(QStringLiteral("scatteringDistanceMetres")).toArray();
    AssignMaterialModel(QStringLiteral("Skin"), workspace, QStringLiteral("worldAssignSkin"));
    TypeField(QStringLiteral("scene/skin/scattering_red_mm"),
              distance.at(0).toDouble() * MILLIMETRES_PER_METRE,
              workspace);
    TypeField(QStringLiteral("scene/skin/scattering_green_mm"),
              distance.at(1).toDouble() * MILLIMETRES_PER_METRE,
              workspace);
    TypeField(QStringLiteral("scene/skin/scattering_blue_mm"),
              distance.at(2).toDouble() * MILLIMETRES_PER_METRE,
              workspace);
    REQUIRE(workspace.Apply() == true);
    WaitForWorld(workspace);

    const QJsonObject eye = record.value(QStringLiteral("eye")).toObject();
    for (const QString& slot : {QStringLiteral("Eye left"), QStringLiteral("Eye right")})
    {
        AssignMaterialModel(slot, workspace, QStringLiteral("worldAssignEye"));
        TypeField(QStringLiteral("scene/eye/cornea_index"),
                  eye.value(QStringLiteral("corneaIndex")).toDouble(),
                  workspace);
        TypeField(QStringLiteral("scene/eye/iris_radius"),
                  eye.value(QStringLiteral("irisRadius")).toDouble(),
                  workspace);
        TypeField(QStringLiteral("scene/eye/limbus_radius"),
                  eye.value(QStringLiteral("limbusRadius")).toDouble(),
                  workspace);
        TypeField(QStringLiteral("scene/eye/iris_depth"), eye.value(QStringLiteral("irisDepth")).toDouble(), workspace);
        TypeField(QStringLiteral("scene/eye/wetness"), eye.value(QStringLiteral("wetness")).toDouble(), workspace);
        REQUIRE(workspace.Apply() == true);
        WaitForWorld(workspace);
    }
    for (const QJsonObject& region : ListHairRegions(record))
    {
        AssignMaterialModel(region.value(QStringLiteral("slot")).toString(),
                            workspace,
                            QStringLiteral("worldAssignHairCard"));
        TypeField(QStringLiteral("scene/hair_card/strand_direction_degrees"),
                  static_cast<float64>(STRAND_DIRECTION_DEGREES),
                  workspace);
        REQUIRE(workspace.Apply() == true);
        WaitForWorld(workspace);
    }
    CheckHumanSlots(DescribeHumanSlots(workspace.GetRenderPreview().Scene()), record);
    REQUIRE(workspace.Save() == true);
    WaitForWorld(workspace);
    REQUIRE(workspace.Dirty() == false);
    REQUIRE(QFile::remove(level) == true);
}

TEST_CASE("Raster benchmark distinguishes a zero sample count from missing invocations", "[editor][profiling]")
{
    const QJsonObject counts =
        DescribeStatistics({ .VertexInvocations = 12, .HasVertexInvocations = true, .HasPassingSamples = true });
    CHECK(counts.value(QStringLiteral("vertex_invocations")).toInteger() == 12);
    CHECK(counts.value(QStringLiteral("fragment_invocations")).isNull() == true);
    CHECK(counts.value(QStringLiteral("passing_samples")).toInteger(-1) == 0);
}

TEST_CASE("Supplied World times lit raster passes", "[.raster-mesh-light-benchmark]")
{
    const QString root = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_PROJECT");
    // A World under the project's assets folder; the reported Staircase2 capture by default.
    QString worldName = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_WORLD");
    if (worldName.isEmpty() == true)
    {
        worldName = QStringLiteral("staircase2.world.json");
    }
    const QString output = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_OUTPUT");
    // Optional PNG of the last measured frame's first exported colour target.
    const QString imagePath = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_IMAGE");
    // Optional comparison against each selected material's ordinary metallic/roughness surface.
    namespace format = ludus::content::scene_format;
    const bool shouldCompareSkin = qEnvironmentVariableIsSet("LUDUS_RASTER_BENCHMARK_SKIN_CONTROL");
    const bool shouldCompareHair = qEnvironmentVariableIsSet("LUDUS_RASTER_BENCHMARK_HAIR_CONTROL");
    const bool shouldCompareEye = qEnvironmentVariableIsSet("LUDUS_RASTER_BENCHMARK_EYE_CONTROL");
    REQUIRE((static_cast<uint32>(shouldCompareSkin) + static_cast<uint32>(shouldCompareHair) +
                 static_cast<uint32>(shouldCompareEye) <=
             1));
    // Optional JSON file holding an editor navigation state (RenderPreview::RestoreNavigation) instead of the
    // default framing of the whole World, for example an orbit pivot, yaw, pitch and zoom inside the scene.
    const QString navigationPath = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_NAVIGATION");
    QString runtime = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_RUNTIME");
    if (runtime.isEmpty() == true)
    {
        runtime = GetDefaultRenderGraphRuntime();
    }
    if (root.isEmpty() == true || output.isEmpty() == true || runtime.isEmpty() == true)
    {
        SKIP("Provide the project and report destination through LUDUS_RASTER_BENCHMARK_PROJECT/OUTPUT; "
             "LUDUS_RASTER_BENCHMARK_RUNTIME overrides the build's default graph and LUDUS_RASTER_BENCHMARK_WORLD "
             "selects another World under the project's assets folder.");
    }
    const RenderScene scene = tests::LoadSuppliedWorld(root, worldName);
    QString error;
    RenderPreview viewport;
    REQUIRE(viewport.SetScene(scene) == true);
    if (navigationPath.isEmpty() == false)
    {
        const QJsonDocument navigation = QJsonDocument::fromJson(tests::ReadTestFile(navigationPath));
        REQUIRE(navigation.isObject() == true);
        viewport.RestoreNavigation(navigation.object());
    }
    renderer::ViewDescription view;
    const QString rainSnapshot = qEnvironmentVariable("LUDUS_RASTER_BENCHMARK_RAIN");
    const bool isRain = rainSnapshot.isEmpty() == false;
    const uint32 width = isRain == true ? ludus::rain_testing::WIDTH : BENCHMARK_WIDTH;
    const uint32 height = isRain == true ? ludus::rain_testing::HEIGHT : BENCHMARK_HEIGHT;
    REQUIRE(viewport.DescribeConventionalView(width, height, view, error) == true);
    if (shouldCompareHair == true || shouldCompareEye == true)
    {
        view.WorldGrid.IsVisible = false;
    }
    RenderGraphExtraction extraction;
    REQUIRE(MakeRenderGraphExtraction(scene, view, 1, extraction, error) == true);

    if (isRain == true)
    {
        const bool isPrepared = PrepareSavedPlayableWorld(root,
                                                          QStringLiteral("assets/") + worldName,
                                                          QStringLiteral("raster"),
                                                          rainSnapshot,
                                                          error);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
        const QByteArray snapshotBytes = tests::ReadTestFile(rainSnapshot);
        ludus::first_person::PlayableSnapshot snapshot;
        REQUIRE(ludus::first_person::DecodePlayableSnapshot({reinterpret_cast<const uint8*>(snapshotBytes.constData()),
                                                             static_cast<usize>(snapshotBytes.size())},
                                                            snapshot) == true);
        const QByteArray directory = QFileInfo(output).absolutePath().toUtf8();
        REQUIRE(ludus::rain_testing::ApplyRoute(snapshot,
                                                extraction.View,
                                                {directory.constData(), static_cast<usize>(directory.size())}) == true);
    }

    rhi::Shutdown();
    // The editor viewport's budgets: its per-frame draw limit decides how fast mesh-light shadow faces complete.
    rhi::DeviceDescription description = MakeViewportDeviceDescription();
    description.EnableGpuTiming = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, { .Width = width, .Height = height }, description, device, surface) ==
            rhi::DeviceStatus::Ready);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == rhi::RasterStatus::Ready);
    QJsonObject result;
    {
        const QByteArray bytes = tests::ReadTestFile(runtime);
        renderer::RenderGraphPackage package;
        REQUIRE(package.Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}) ==
                renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs =
            package.GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        INFO("Supply a cooked lit raster runtime package.");
        REQUIRE((programs.HasClusteredForward == true || shouldCompareHair == true ||
                 ((shouldCompareEye == true || isRain == true) && programs.HasClusteredDeferred == true)));
        if (shouldCompareEye == true)
        {
            REQUIRE(programs.HasClusteredDeferred == true);
        }
        if (shouldCompareHair == true)
        {
            REQUIRE(programs.HasClusteredDeferred == false);
        }
        renderer::RenderGraph graph;
        rhi::RasterStatus status = graph.Initialize(device, package.GetPlan(), programs, nullptr, width, height);
        QElapsedTimer timer;
        timer.start();
        const auto waitReady = [&graph, &timer](rhi::RasterStatus initial) {
            rhi::RasterStatus current = initial;
            while (current == rhi::RasterStatus::Pending && timer.elapsed() < PREPARATION_TIMEOUT_MILLISECONDS)
            {
                QThread::msleep(1);
                current = graph.Poll();
            }
            REQUIRE(current == rhi::RasterStatus::Ready);
        };
        waitReady(status);
        renderer::RenderGraphReport report;
        timer.restart();
        status = graph.Update({extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())},
                              {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())},
                              {&extraction.View, 1},
                              extraction.Revision,
                              renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                              report,
                              &extraction.ShaderInputs);
        waitReady(status);
        const float64 preparationMilliseconds =
            static_cast<float64>(timer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
        const auto renderFrame = [&]() {
            REQUIRE(rhi::ArmGpuTiming(device) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken completion;
            REQUIRE(graph.Render(surface, width, height, completion) == rhi::RasterStatus::Ready);
            timer.restart();
            rhi::RasterStatus frameStatus = rhi::GetStatus(device, completion);
            while (frameStatus == rhi::RasterStatus::Pending && timer.elapsed() < PREPARATION_TIMEOUT_MILLISECONDS)
            {
                QThread::msleep(1);
                frameStatus = rhi::GetStatus(device, completion);
            }
            REQUIRE(frameStatus == rhi::RasterStatus::Ready);
            rhi::GpuTiming timing;
            REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
            REQUIRE(timing.State == rhi::GpuTimingState::Available);
            return static_cast<float64>(timing.DurationNanoseconds) / NANOSECONDS_PER_MILLISECOND;
        };
        // Frames that draw cached mesh-light shadow faces are reported apart from the measured steady state.
        QJsonArray fillFrames;
        while (graph.GetReport().PendingMeshLightShadowFaces != 0 &&
               static_cast<uint32>(fillFrames.size()) < MAX_SHADOW_FILL_FRAMES)
        {
            fillFrames.append(renderFrame());
        }
        REQUIRE(graph.GetReport().PendingMeshLightShadowFaces == 0);
        QJsonArray frames;
        QJsonArray cpuRenderMilliseconds;
        QJsonArray passFrames;
        QJsonArray passNames;
        QJsonArray passStatistics;
        QJsonArray droppedPasses;
        QJsonArray statisticsFrameMilliseconds;
        QJsonArray statisticsCpuMilliseconds;
        bool hasVertexQueries = false;
        bool hasFragmentQueries = false;
        bool hasOcclusionQueries = false;
        // Alternate the pair order. Keep the existing timing series free of counter overhead.
        constexpr uint32 PAIR_SIZE = 2;
        for (uint32 iteration = 0; iteration < PAIR_SIZE * (WARMUP_FRAMES + MEASURED_FRAMES); ++iteration)
        {
            const uint32 frame = iteration / PAIR_SIZE;
            const bool shouldMeasure = iteration % PAIR_SIZE == frame % PAIR_SIZE;
            REQUIRE(rhi::ArmGpuTiming(device) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::ArmGpuPassTimings(device, shouldMeasure) == rhi::RasterStatus::Ready);
            rhi::SubmissionToken completion;
            timer.restart();
            status = graph.Render(surface, width, height, completion);
            const float64 cpuMilliseconds = static_cast<float64>(timer.nsecsElapsed()) / NANOSECONDS_PER_MILLISECOND;
            REQUIRE(status == rhi::RasterStatus::Ready);
            timer.restart();
            status = rhi::GetStatus(device, completion);
            while (status == rhi::RasterStatus::Pending && timer.elapsed() < PREPARATION_TIMEOUT_MILLISECONDS)
            {
                QThread::msleep(1);
                status = rhi::GetStatus(device, completion);
            }
            REQUIRE(status == rhi::RasterStatus::Ready);
            rhi::GpuTiming timing;
            rhi::GpuPassTimings passes;
            REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::GetGpuPassTimings(device, passes) == rhi::RasterStatus::Ready);
            REQUIRE(timing.State == rhi::GpuTimingState::Available);
            REQUIRE(passes.State == rhi::GpuTimingState::Available);
            if (frame < WARMUP_FRAMES)
            {
                continue;
            }
            const float64 frameMilliseconds =
                static_cast<float64>(timing.DurationNanoseconds) / NANOSECONDS_PER_MILLISECOND;
            if (passNames.isEmpty() == true)
            {
                // Name each physical pass by its innermost scope, as the viewport statistics do, so the deferred
                // sub-passes of one graph pass stay apart.
                for (usize pass = 0; pass < passes.Count; ++pass)
                {
                    passNames.append(QString::fromUtf8(passes.Passes[pass].InnerScope.Name.GetData()));
                }
            }
            REQUIRE(static_cast<usize>(passNames.size()) == passes.Count);
            for (usize pass = 0; pass < passes.Count; ++pass)
            {
                REQUIRE(passNames.at(static_cast<qsizetype>(pass)).toString() ==
                        QString::fromUtf8(passes.Passes[pass].InnerScope.Name.GetData()));
            }
            if (shouldMeasure == true)
            {
                statisticsFrameMilliseconds.append(frameMilliseconds);
                statisticsCpuMilliseconds.append(cpuMilliseconds);
                hasVertexQueries = passes.HasVertexQueries;
                hasFragmentQueries = passes.HasFragmentQueries;
                hasOcclusionQueries = passes.HasOcclusionQueries;
                QJsonArray counts;
                for (usize pass = 0; pass < passes.Count; ++pass)
                {
                    counts.append(DescribeStatistics(passes.Passes[pass].Statistics));
                }
                passStatistics.append(counts);
                droppedPasses.append(static_cast<qint64>(passes.DroppedPasses));
                continue;
            }
            frames.append(frameMilliseconds);
            cpuRenderMilliseconds.append(cpuMilliseconds);
            QJsonArray passMilliseconds;
            for (usize pass = 0; pass < passes.Count; ++pass)
            {
                passMilliseconds.append(passes.Passes[pass].Timing.State == rhi::GpuTimingState::Available
                                            ? static_cast<float64>(passes.Passes[pass].Timing.DurationNanoseconds) /
                                                  NANOSECONDS_PER_MILLISECOND
                                            : -1.0);
            }
            passFrames.append(passMilliseconds);
        }
        const auto readImage = [&]() {
            const renderer::RenderGraphPlan plan = package.GetPlan();
            uint32 exported = static_cast<uint32>(plan.Resources.GetSize());
            for (usize resource = 0; resource < plan.Resources.GetSize(); ++resource)
            {
                if (plan.Resources[resource].IsExported != 0 &&
                    plan.Resources[resource].Kind == ludus::content::render_graph_format::Aspect::Color)
                {
                    exported = static_cast<uint32>(resource);
                    break;
                }
            }
            REQUIRE(exported < plan.Resources.GetSize());
            rhi::TextureHandle texture;
            rhi::TextureAspect aspect = rhi::TextureAspect::Color;
            REQUIRE(graph.GetExport(exported, texture, aspect) == rhi::RasterStatus::Ready);
            OffscreenFrameReader reader;
            REQUIRE(reader.Begin(device, texture, width, height) == true);
            timer.restart();
            OffscreenReadStatus read = reader.Poll();
            while (read == OffscreenReadStatus::Pending && timer.elapsed() < PREPARATION_TIMEOUT_MILLISECONDS)
            {
                QThread::msleep(1);
                read = reader.Poll();
            }
            REQUIRE(read == OffscreenReadStatus::Complete);
            return reader.TakeImage();
        };
        if (imagePath.isEmpty() == false)
        {
            REQUIRE(readImage().save(imagePath, "PNG") == true);
        }
        const renderer::RenderGraphAllocationReport allocations = graph.GetAllocationReport();
        // The control changes only the scattering model. Geometry, texture, mask, camera and lights are shared.
        QJsonObject materialControl;
        if (shouldCompareSkin == true || shouldCompareHair == true || shouldCompareEye == true)
        {
            QVector<renderer::SceneShaderMaterial> controlMaterials = extraction.Materials;
            const format::MaterialModel model = shouldCompareHair == true  ? format::MaterialModel::HairCard
                                                : shouldCompareEye == true ? format::MaterialModel::Eye
                                                                           : format::MaterialModel::Skin;
            qsizetype materialCount = 0;
            qsizetype hairMaterial = -1;
            for (qsizetype materialIndex = 0; materialIndex < controlMaterials.size(); ++materialIndex)
            {
                renderer::SceneShaderMaterial& material = controlMaterials[materialIndex];
                if (material.Scattering.Model == model)
                {
                    material.Scattering = {};
                    ++materialCount;
                    hairMaterial = materialIndex;
                }
            }
            REQUIRE(materialCount > 0);
            renderer::SceneShaderInputs controlInputs = extraction.ShaderInputs;
            controlInputs.Materials = {controlMaterials.constData(), static_cast<usize>(controlMaterials.size())};
            uint64 revision = extraction.Revision;
            const auto prepare = [&](const renderer::SceneShaderInputs& inputs) {
                ++revision;
                waitReady(graph.Update({extraction.Meshes.constData(), static_cast<usize>(extraction.Meshes.size())},
                                       {extraction.Items.constData(), static_cast<usize>(extraction.Items.size())},
                                       {&extraction.View, 1},
                                       revision,
                                       renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                       report,
                                       &inputs));
            };
            const auto measureBlock = [&]() {
                QJsonArray block;
                for (uint32 frame = 0; frame < WARMUP_FRAMES + MEASURED_FRAMES; ++frame)
                {
                    const float64 milliseconds = renderFrame();
                    if (frame >= WARMUP_FRAMES)
                    {
                        block.append(milliseconds);
                    }
                }
                return block;
            };
            QJsonArray controlBlocks;
            QJsonArray authoredBlocks;
            uint64 controlDeferredPeakBytes = 0;
            uint64 authoredDeferredPeakBytes = 0;
            const auto getDeferredBytes = [&graph]() {
                const renderer::RenderGraphAllocationReport allocation = graph.GetAllocationReport();
                return allocation.DeferredAttachmentBytes + allocation.DeferredSkinAttachmentBytes +
                       allocation.DeferredSkyVisibilityAttachmentBytes;
            };
            for (uint32 block = 0; block < MATERIAL_CONTROL_BLOCKS; ++block)
            {
                prepare(controlInputs);
                controlBlocks.append(measureBlock());
                const uint64 controlBytes = getDeferredBytes();
                controlDeferredPeakBytes =
                    controlBytes > controlDeferredPeakBytes ? controlBytes : controlDeferredPeakBytes;
                prepare(extraction.ShaderInputs);
                authoredBlocks.append(measureBlock());
                const uint64 authoredBytes = getDeferredBytes();
                authoredDeferredPeakBytes =
                    authoredBytes > authoredDeferredPeakBytes ? authoredBytes : authoredDeferredPeakBytes;
            }
            if (imagePath.isEmpty() == false)
            {
                prepare(controlInputs);
                static_cast<void>(measureBlock());
                QString controlPath = imagePath;
                controlPath.replace(QStringLiteral(".png"), QStringLiteral("-control.png"));
                REQUIRE(readImage().save(controlPath, "PNG") == true);
            }
            materialControl = {
                {shouldCompareHair == true  ? QStringLiteral("hair_materials")
                 : shouldCompareEye == true ? QStringLiteral("eye_materials")
                                            : QStringLiteral("skin_materials"),
                 materialCount},
                {QStringLiteral("control_peak_deferred_bytes"), static_cast<qint64>(controlDeferredPeakBytes)},
                {QStringLiteral("authored_peak_deferred_bytes"), static_cast<qint64>(authoredDeferredPeakBytes)},
                {QStringLiteral("control_gpu_frame_ms"), controlBlocks},
                {QStringLiteral("authored_gpu_frame_ms"), authoredBlocks}};
            if (shouldCompareHair == true)
            {
                REQUIRE(materialCount == 1);
                const auto captureRibbon = [&](const renderer::RenderGraphMesh& mesh,
                                               const renderer::RenderGraphItem& item,
                                               const renderer::SceneShaderInputs& inputs) {
                    waitReady(graph.Update({&mesh, 1},
                                           {&item, 1},
                                           {&extraction.View, 1},
                                           ++revision,
                                           renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                           report,
                                           &inputs));
                    static_cast<void>(renderFrame());
                    return readImage();
                };
                const QJsonObject overdraw = MeasureHairOverdraw(extraction, hairMaterial, captureRibbon);
                materialControl.insert(QStringLiteral("overdraw"), overdraw);
                prepare(extraction.ShaderInputs);
            }
        }
        result = {
            {QStringLiteral("adapter"), QString::fromUtf8(adapter.Name)},
            {QStringLiteral("world"), worldName},
            {QStringLiteral("runtime"), runtime},
            {QStringLiteral("profile"),
             programs.HasClusteredDeferred == true  ? QStringLiteral("ClusteredDeferred")
             : programs.HasClusteredForward == true ? QStringLiteral("ClusteredForward")
                                                    : QStringLiteral("ForwardLit")},
            {QStringLiteral("width"), static_cast<int32>(width)},
            {QStringLiteral("height"), static_cast<int32>(height)},
            {QStringLiteral("deferred_attachment_bytes"), static_cast<qint64>(allocations.DeferredAttachmentBytes)},
            {QStringLiteral("deferred_skin_allocations"), static_cast<qint64>(allocations.DeferredSkinAllocations)},
            {QStringLiteral("deferred_skin_attachment_bytes"),
             static_cast<qint64>(allocations.DeferredSkinAttachmentBytes)},
            {QStringLiteral("mesh_light_polygons"), static_cast<qint64>(graph.GetReport().Resources.MeshLightPolygons)},
            {QStringLiteral("mesh_light_bytes"), static_cast<qint64>(graph.GetReport().Resources.MeshLightBytes)},
            {QStringLiteral("mesh_light_shadow_casters"),
             static_cast<qint64>(graph.GetReport().Resources.MeshLightShadowCasters)},
            {QStringLiteral("unshadowed_mesh_lights"),
             static_cast<qint64>(graph.GetReport().Resources.UnshadowedMeshLights)},
            {QStringLiteral("mesh_light_shadow_faces"),
             static_cast<qint64>(graph.GetReport().Resources.MeshLightShadowFaces)},
            {QStringLiteral("preparation_ms"), preparationMilliseconds},
            {QStringLiteral("shadow_fill_gpu_frame_ms"), fillFrames},
            {QStringLiteral("cpu_render_ms"), cpuRenderMilliseconds},
            {QStringLiteral("gpu_frame_ms"), frames},
            {QStringLiteral("pass_names"), passNames},
            {QStringLiteral("pass_ms"), passFrames},
            {QStringLiteral("pass_statistics"), passStatistics},
            {QStringLiteral("statistics_dropped_passes"), droppedPasses},
            {QStringLiteral("has_vertex_queries"), hasVertexQueries},
            {QStringLiteral("has_fragment_queries"), hasFragmentQueries},
            {QStringLiteral("has_occlusion_queries"), hasOcclusionQueries},
            {QStringLiteral("statistics_gpu_frame_ms"), statisticsFrameMilliseconds},
            {QStringLiteral("statistics_cpu_render_ms"), statisticsCpuMilliseconds},
            {QStringLiteral("skin_control"), shouldCompareSkin == true ? materialControl : QJsonObject{}},
            {QStringLiteral("hair_control"), shouldCompareHair == true ? materialControl : QJsonObject{}},
            {QStringLiteral("eye_control"), shouldCompareEye == true ? materialControl : QJsonObject{}}};
    }
    static_cast<void>(rhi::DestroyDevice(device));
    rhi::Shutdown();
    QFile file(output);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
    const QByteArray serialized = QJsonDocument(result).toJson(QJsonDocument::Indented);
    REQUIRE(file.write(serialized) == serialized.size());
}
