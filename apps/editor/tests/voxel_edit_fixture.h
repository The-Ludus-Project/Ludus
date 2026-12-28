#pragma once

#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/voxel_edit_session.h"
#include "internal/world_document.h"
#include "internal/world_voxel_panel.h"

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QPushButton>
#include <QString>
#include <catch2/catch_test_macros.hpp>

/// Project files and panel gestures shared by the voxel editing and World and grid save tests.
namespace ludus::editor::tests::voxel_fixture
{
inline QByteArray ReadSchema()
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    return schema;
}

inline void WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

inline void WriteSeamLuvox(const QString& path)
{
    content::voxel::VoxelGrid grid;
    REQUIRE(content::voxel::TryParseVoxelSource(R"({
        "format": "ludus.voxel-source",
        "version": 1,
        "cellSizeMetres": 0.25,
        "size": [32, 32, 16],
        "palette": [
            {"baseColor": [180, 170, 160]},
            {"baseColor": [60, 130, 220], "roughness": 0.4},
            {"baseColor": [255, 210, 100], "emission": 15}
        ],
        "boxes": [
            {"minimum": [12, 12, 4], "maximum": [20, 20, 10], "material": 1}
        ]
    })",
                                                grid)
                .IsSuccess() == true);
    foundation::Array<foundation::uint8> cooked;
    REQUIRE(content::voxel::TryCookVoxelGrid(grid, cooked).IsSuccess() == true);
    WriteBytes(path,
               QByteArray(reinterpret_cast<const char*>(cooked.GetData()), static_cast<qsizetype>(cooked.GetSize())));
}

inline QString WriteVoxelWorld(const QDir& project,
                               const QString& assetRelativePath,
                               QString& outVoxelEntityKey,
                               QString* outOtherKeyOrNull = nullptr,
                               foundation::uint8 firstByte = 1,
                               const QString& worldName = QStringLiteral("voxel-edit.world.json"))
{
    QString error;
    WorldDocument world;
    REQUIRE(world.LoadSchema(ReadSchema(), error) == true);
    REQUIRE(world.New(error) == true);
    SequentialEntropy entropy;
    entropy.NextByte = firstByte;
    const foundation::identity::EntropySource source = MakeSequentialEntropySource(entropy);
    REQUIRE(CreateWorldObject(world, source, QStringLiteral("Voxel Grid"), outVoxelEntityKey, error) == true);
    const QJsonObject entity = world.Entity(outVoxelEntityKey);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject voxelValues = components.value(GetVoxelComponentId()).toObject();
    voxelValues.insert(QStringLiteral("asset"), assetRelativePath);
    components.insert(GetVoxelComponentId(), voxelValues);
    REQUIRE(world.Edit(outVoxelEntityKey, components, entity.value(QStringLiteral("name")).toString(), error) == true);
    if (outOtherKeyOrNull != nullptr)
    {
        REQUIRE(CreateWorldObject(world, source, QStringLiteral("Voxel Grid"), *outOtherKeyOrNull, error) == true);
        voxelValues.insert(QStringLiteral("asset"), QStringLiteral("other.luvox"));
        components.insert(GetVoxelComponentId(), voxelValues);
        REQUIRE(world.Edit(*outOtherKeyOrNull, components, QStringLiteral("Other grid"), error) == true);
    }
    QString sunKey;
    REQUIRE(CreateWorldObject(world, source, QStringLiteral("Directional Light"), sunKey, error) == true);
    const QString worldPath = project.filePath(worldName);
    WriteBytes(worldPath, world.Encode());
    return worldPath;
}

inline QByteArray ReadAsset(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

inline void ClickButton(QWidget& inoutParent, const QString& name)
{
    QPushButton* buttonOrNull = inoutParent.findChild<QPushButton*>(name);
    REQUIRE(buttonOrNull != nullptr);
    REQUIRE(buttonOrNull->isEnabled() == true);
    buttonOrNull->click();
}

inline void EditSeam(WorldVoxelPanel& inoutPanel)
{
    inoutPanel.InspectPickedCell({ .X = 15, .Y = 2, .Z = 5 });
    ClickButton(inoutPanel, QStringLiteral("worldVoxelApply"));
    REQUIRE(content::voxel::GetVoxelCell(inoutPanel.GetSession().GetPublishedGrid(), 15, 2, 5) == 1);
    REQUIRE(inoutPanel.GetSession().GetLastReport().RebuiltChunkCount == 2);
}
} // namespace ludus::editor::tests::voxel_fixture
