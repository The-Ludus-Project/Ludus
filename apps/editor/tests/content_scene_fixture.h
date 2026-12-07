#pragma once

// A cooked scene project for Content browser and World reference tests: two textures, two
// materials and one asset of each other kind, with a valid assets/catalog.json.

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtEndian>

namespace ludus::editor::content_scene_fixture
{
using foundation::uint32;

/// Write `bytes` to `path`, replacing it.
inline void WriteFixtureBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Texel colours of the synthetic cooked textures, RGBA8.
inline constexpr uint32 OPAQUE_RED = 0xff0000ffU;
inline constexpr uint32 OPAQUE_BLUE = 0xffff0000U;
inline constexpr uint32 CLEAR_GREEN = 0x0000ff00U;
/// Bytes per texel in a cooked texture record.
inline constexpr uint32 TEXEL_BYTES = 4;

/// Write a cooked texture record: width, height and byte count (little endian), then the texels.
inline void WriteTexture(const QString& path, uint32 width, uint32 height, const QVector<uint32>& texels)
{
    QByteArray bytes;
    for (const uint32 field : {width, height, width * height * TEXEL_BYTES})
    {
        const uint32 little = qToLittleEndian(field);
        bytes.append(reinterpret_cast<const char*>(&little), sizeof(little));
    }
    for (const uint32 texel : texels)
    {
        const uint32 little = qToLittleEndian(texel);
        bytes.append(reinterpret_cast<const char*>(&little), sizeof(little));
    }
    WriteFixtureBytes(path, bytes);
}
inline QJsonObject MakeRecord(const QString& kind, // NOLINT(bugprone-easily-swappable-parameters)
                              const QString& key,
                              const QStringList& dependencies = {})
{
    QJsonObject record;
    record.insert(QStringLiteral("kind"), kind);
    record.insert(QStringLiteral("key"), key);
    record.insert(QStringLiteral("path"), QStringLiteral("assets/objects/%1.bin").arg(key));
    record.insert(QStringLiteral("dependencies"), QJsonArray::fromStringList(dependencies));
    return record;
}
/// A cooked scene project with two textures, two materials and one asset of each other kind. textureKey names the
/// checker texture's artifact, so a test can "recook" it.
inline void WriteSceneProject(const QString& root, // NOLINT(bugprone-easily-swappable-parameters)
                              const QString& textureKey = QStringLiteral("checker1"))
{
    REQUIRE(QDir(root).mkpath(QStringLiteral("assets/objects")));
    const auto object = [&root](const QString& key) {
        return QDir(root).filePath(QStringLiteral("assets/objects/%1.bin").arg(key));
    };
    WriteTexture(object(textureKey), 2, 2, {OPAQUE_RED, OPAQUE_BLUE, OPAQUE_BLUE, OPAQUE_RED});
    WriteTexture(object(QStringLiteral("glass1")), 1, 1, {CLEAR_GREEN});
    WriteFixtureBytes(
        object(QStringLiteral("brick1")),
        QByteArrayLiteral(R"({"texture":"texture/checker","metallic":0,"roughness":0.8,"emission":[0,0,0],)"
                          R"("source_material":{"name":"Brick wall"}})"));
    WriteFixtureBytes(object(QStringLiteral("gold1")),
                      QByteArrayLiteral(R"({"metallic":1,"roughness":0.3,"emission":[0,0,0]})"));
    for (const QString& key : {QStringLiteral("quad1"), QStringLiteral("main1"), QStringLiteral("cc01")})
    {
        WriteFixtureBytes(object(key), QByteArrayLiteral("opaque"));
    }
    QJsonObject resources;
    resources.insert(QStringLiteral("texture/checker"), MakeRecord(QStringLiteral("texture"), textureKey));
    resources.insert(QStringLiteral("texture/glass"), MakeRecord(QStringLiteral("texture"), QStringLiteral("glass1")));
    resources.insert(
        QStringLiteral("material/brick"),
        MakeRecord(QStringLiteral("material"), QStringLiteral("brick1"), {QStringLiteral("texture/checker")}));
    resources.insert(QStringLiteral("material/gold"), MakeRecord(QStringLiteral("material"), QStringLiteral("gold1")));
    resources.insert(QStringLiteral("mesh/quad"), MakeRecord(QStringLiteral("mesh"), QStringLiteral("quad1")));
    resources.insert(QStringLiteral("scene/main"),
                     MakeRecord(QStringLiteral("scene"), QStringLiteral("main1"), {QStringLiteral("material/brick")}));
    resources.insert(QStringLiteral("license/cc0"), MakeRecord(QStringLiteral("license"), QStringLiteral("cc01")));
    for (QJsonObject::iterator item = resources.begin(); item != resources.end(); ++item)
    {
        QJsonObject record = item.value().toObject();
        QFile file(QDir(root).filePath(record.value(QStringLiteral("path")).toString()));
        REQUIRE(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        record.insert(QStringLiteral("bytes"), bytes.size());
        record.insert(QStringLiteral("sha256"),
                      QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()));
        QJsonObject bindings;
        for (const QJsonValue dependency : record.value(QStringLiteral("dependencies")).toArray())
        {
            const QString id = dependency.toString();
            bindings.insert(id, resources.value(id).toObject().value(QStringLiteral("key")));
        }
        record.insert(QStringLiteral("dependency_keys"), bindings);
        item.value() = record;
    }
    QJsonObject catalog;
    catalog.insert(QStringLiteral("resources"), resources);
    catalog.insert(QStringLiteral("version"), 1);
    WriteFixtureBytes(QDir(root).filePath(QStringLiteral("assets/catalog.json")), QJsonDocument(catalog).toJson());
}
} // namespace ludus::editor::content_scene_fixture
