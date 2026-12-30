#pragma once

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/detector_measurement.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>

// World documents, edits and CPU measurements shared by the virtual detector's Editor tests.
namespace ludus::editor::tests
{
inline WorldDocument MakeDefaultWorld(const QString& projectRoot = {})
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error, projectRoot) == true);
    REQUIRE(world.New(error) == true);
    return world;
}
inline WorldDocument Reopen(const WorldDocument& world)
{
    WorldDocument reopened = MakeDefaultWorld();
    QString error;
    const bool isLoaded = reopened.Load(world.Encode(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return reopened;
}
inline bool TryAddPreset(WorldDocument& inoutWorld, const QString& preset, QString& outKey, QString& outError)
{
    SequentialEntropy entropy;
    const QJsonArray entities = inoutWorld.Draft().value(QStringLiteral("entities")).toArray();
    entropy.NextByte = static_cast<foundation::uint8>(entities.size() + 1);
    return CreateWorldObject(inoutWorld, MakeSequentialEntropySource(entropy), preset, outKey, outError);
}
inline QString AddPreset(WorldDocument& inoutWorld, const QString& preset)
{
    QString key;
    QString error;
    const bool isCreated = TryAddPreset(inoutWorld, preset, key, error);
    INFO(error.toStdString());
    REQUIRE(isCreated == true);
    return key;
}
inline bool EditComponent(WorldDocument& inoutWorld,
                          // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): entity key, then component id
                          const QString& key,
                          const QString& component,
                          const QJsonObject& changes,
                          QString& outError)
{
    const QJsonObject entity = inoutWorld.Entity(key);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject values = components.value(component).toObject();
    for (QJsonObject::const_iterator change = changes.constBegin(); change != changes.constEnd(); ++change)
    {
        values.insert(change.key(), change.value());
    }
    components.insert(component, values);
    return inoutWorld.Edit(key, components, entity.value(QStringLiteral("name")).toString(), outError);
}
inline RenderScene LoadScene(const WorldDocument& world, bool shouldComposeLighting = false)
{
    const QTemporaryDir root;
    REQUIRE(root.isValid() == true);
    RenderScene scene;
    QString error;
    const bool isLoaded = RenderScene::Load(root.path(), world, scene, error, shouldComposeLighting);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    return scene;
}
inline DetectorMeasurement Measure(const RenderScene& scene)
{
    DetectorMeasurement measurement;
    const QString problem = MeasureWorldDetector(scene, measurement);
    INFO(problem.toStdString());
    REQUIRE(problem.isEmpty() == true);
    return measurement;
}
inline void RequireEqualCells(const DetectorMeasurement& first, const DetectorMeasurement& second)
{
    REQUIRE(first.Cells.size() == second.Cells.size());
    qsizetype differentCells = 0;
    for (qsizetype index = 0; index < first.Cells.size(); ++index)
    {
        const graphics::renderer::VirtualDetectorCell& left = first.Cells[index];
        const graphics::renderer::VirtualDetectorCell& right = second.Cells[index];
        const bool isEqual = left.Status == right.Status && left.PositionWorld == right.PositionWorld &&
                             left.Field.Real == right.Field.Real && left.Field.Imaginary == right.Field.Imaginary &&
                             left.DiffractedField.Real == right.DiffractedField.Real &&
                             left.DiffractedField.Imaginary == right.DiffractedField.Imaginary &&
                             left.RelativePower == right.RelativePower &&
                             left.IsDirectVisible == right.IsDirectVisible &&
                             left.HasBlockedPath == right.HasBlockedPath;
        differentCells += isEqual == true ? 0 : 1;
    }
    CHECK(differentCells == 0);
}
inline void ShowScene(RenderPreview& inoutPreview, RenderScene scene, foundation::float32 cameraZ)
{
    scene.Cameras.clear();
    PreviewCamera camera;
    camera.Id = QStringLiteral("detector-camera");
    camera.Sample.Pose.Position = {0, 0, static_cast<foundation::float64>(cameraZ)};
    camera.Sample.Lens.Projection = gameplay::camera::CameraProjection::PerspectiveInfinite;
    camera.Sample.Lens.NearPlane = 0.01F;
    scene.Cameras.append(camera);
    REQUIRE(inoutPreview.SetScene(scene) == true);
    inoutPreview.Navigate(0, {0, 0}, 1, false);
}
} // namespace ludus::editor::tests
