#include "internal/play_start.h"

#include "internal/builtin_world.h"
#include "internal/editor_file_write.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QStringList>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;

constexpr QLatin1StringView VERSION_FIELD = "version"_L1;
constexpr QLatin1StringView WORLD_FIELD = "world"_L1;
constexpr QLatin1StringView CONTROLLER_FIELD = "controller"_L1;
constexpr QLatin1StringView SPAWN_FIELD = "spawn"_L1;
constexpr QLatin1StringView RENDERER_FIELD = "renderer"_L1;
constexpr QLatin1StringView WORLD_SUFFIX = ".world.json"_L1;

bool IsValidSpawnKey(const QString& spawn)
{
    if (spawn.isEmpty() == true || static_cast<foundation::usize>(spawn.toUtf8().size()) > MAX_PLAY_START_SPAWN_BYTES)
    {
        return false;
    }
    for (const QChar character : spawn)
    {
        if (character.isPrint() == false || character.isSpace() == true)
        {
            return false;
        }
    }
    return true;
}
} // namespace

QString GetPlayControllerName(PlayController controller)
{
    switch (controller)
    {
        case PlayController::FirstPerson:
            return QStringLiteral("firstPerson");
    }
    return {};
}

QString GetPlayRendererName(PlayRenderer renderer)
{
    switch (renderer)
    {
        case PlayRenderer::Raster:
            return QStringLiteral("raster");
    }
    return {};
}

bool IsValidPlayStartWorld(const QString& world)
{
    if (world.isEmpty() == true || static_cast<foundation::usize>(world.toUtf8().size()) > MAX_PLAY_START_WORLD_BYTES ||
        world.endsWith(WORLD_SUFFIX) == false || world.size() == WORLD_SUFFIX.size() ||
        world.contains(QLatin1Char('\\')) == true || world.contains(QLatin1Char(':')) == true ||
        QDir::isAbsolutePath(world) == true)
    {
        return false;
    }
    for (const QString& segment : world.split(QLatin1Char('/')))
    {
        if (segment.isEmpty() == true || segment == "."_L1 || segment == ".."_L1)
        {
            return false;
        }
        for (const QChar character : segment)
        {
            if (character.isPrint() == false)
            {
                return false;
            }
        }
    }
    return true;
}

bool ParsePlayStartSettings(const QByteArray& bytes,
                            PlayStartSettings& outSettings,
                            QString& outError,
                            QString* outUnsupportedRendererOrNull)
{
    if (bytes.size() > MAX_PLAY_START_BYTES)
    {
        outError = QStringLiteral("The Play start file is larger than %1 bytes.").arg(MAX_PLAY_START_BYTES);
        return false;
    }
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || document.isObject() == false)
    {
        outError = QStringLiteral("The Play start file is not a JSON object.");
        return false;
    }
    const QJsonObject root = document.object();
    const QStringList allowed{VERSION_FIELD, WORLD_FIELD, CONTROLLER_FIELD, SPAWN_FIELD, RENDERER_FIELD};
    for (const QString& key : root.keys())
    {
        if (allowed.contains(key) == false)
        {
            outError = QStringLiteral("The Play start file has an unknown field '%1'.").arg(key);
            return false;
        }
    }
    const QJsonValue version = root.value(VERSION_FIELD);
    if (version.isDouble() == false || version.toDouble() != static_cast<foundation::float64>(PLAY_START_VERSION))
    {
        outError = version.isDouble() == true
                       ? QStringLiteral("The Play start file has version %1; this editor reads version %2.")
                             .arg(version.toDouble())
                             .arg(PLAY_START_VERSION)
                       : QStringLiteral("The Play start file needs a numeric 'version'.");
        return false;
    }
    PlayStartSettings settings;
    settings.World = root.value(WORLD_FIELD).toString();
    if (IsValidPlayStartWorld(settings.World) == false)
    {
        outError = QStringLiteral("'world' must be a project-relative .world.json path inside the project.");
        return false;
    }
    const QString controller = root.value(CONTROLLER_FIELD).toString();
    if (controller != GetPlayControllerName(PlayController::FirstPerson))
    {
        outError =
            QStringLiteral("'controller' must be \"%1\".").arg(GetPlayControllerName(PlayController::FirstPerson));
        return false;
    }
    settings.Controller = PlayController::FirstPerson;
    settings.Spawn = root.value(SPAWN_FIELD).toString();
    if (IsValidSpawnKey(settings.Spawn) == false)
    {
        outError =
            QStringLiteral("'spawn' must be a World entity key of at most %1 bytes.").arg(MAX_PLAY_START_SPAWN_BYTES);
        return false;
    }
    const QString renderer = root.value(RENDERER_FIELD).toString();
    const bool isRaster = renderer == GetPlayRendererName(PlayRenderer::Raster);
    const bool isNamedRenderer =
        renderer.isEmpty() == false &&
        static_cast<foundation::usize>(renderer.toUtf8().size()) <= MAX_PLAY_START_RENDERER_BYTES;
    if (isRaster == false && (outUnsupportedRendererOrNull == nullptr || isNamedRenderer == false))
    {
        outError = QStringLiteral("'renderer' must be \"%1\"; the built-in player draws only engine Raster.")
                       .arg(GetPlayRendererName(PlayRenderer::Raster));
        return false;
    }
    settings.Renderer = PlayRenderer::Raster;
    outSettings = foundation::Move(settings);
    if (outUnsupportedRendererOrNull != nullptr)
    {
        *outUnsupportedRendererOrNull = isRaster == true ? QString() : renderer;
    }
    outError.clear();
    return true;
}

QByteArray EncodePlayStartSettings(const PlayStartSettings& settings)
{
    // Hand-ordered in the documented field order; QJsonObject would sort the keys. A one-element compact
    // array is the JSON string literal between its brackets.
    const auto quote = [](const QString& text) {
        return QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact).mid(1).chopped(1);
    };
    QByteArray bytes("{\n");
    bytes += "  \"version\": " + QByteArray::number(PLAY_START_VERSION) + ",\n";
    bytes += "  \"world\": " + quote(settings.World) + ",\n";
    bytes += "  \"controller\": " + quote(GetPlayControllerName(settings.Controller)) + ",\n";
    bytes += "  \"spawn\": " + quote(settings.Spawn) + ",\n";
    bytes += "  \"renderer\": " + quote(GetPlayRendererName(settings.Renderer)) + "\n";
    bytes += "}\n";
    return bytes;
}

PlayStartReadStatus ReadPlayStartSettings(const QString& root,
                                          PlayStartSettings& outSettings,
                                          QString& outError,
                                          QString* outUnsupportedRendererOrNull)
{
    if (outUnsupportedRendererOrNull != nullptr)
    {
        outUnsupportedRendererOrNull->clear();
    }
    const QString path = QDir(root).filePath(QString::fromLatin1(PLAY_START_FILE_NAME));
    const QFileInfo info(path);
    if (info.exists() == false && info.isSymLink() == false)
    {
        outError.clear();
        return PlayStartReadStatus::Missing;
    }
    QFile file(path);
    if (info.isFile() == false || info.size() > MAX_PLAY_START_BYTES || file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Cannot read %1. Choose Play Settings... in the Play menu to save a new Play start.")
                       .arg(QString::fromLatin1(PLAY_START_FILE_NAME));
        return PlayStartReadStatus::Invalid;
    }
    const QByteArray bytes = file.read(MAX_PLAY_START_BYTES + 1);
    QString error;
    QString unsupportedRenderer;
    if (ParsePlayStartSettings(bytes, outSettings, error, &unsupportedRenderer) == false)
    {
        outError = QStringLiteral("%1: %2 Choose Play Settings... in the Play menu to save a new Play start.")
                       .arg(QString::fromLatin1(PLAY_START_FILE_NAME), error);
        return PlayStartReadStatus::Invalid;
    }
    if (unsupportedRenderer.isEmpty() == false)
    {
        if (outUnsupportedRendererOrNull != nullptr)
        {
            *outUnsupportedRendererOrNull = unsupportedRenderer;
        }
        outError = QStringLiteral("%1 asks Play to draw with \"%2\", which the built-in first-person player cannot "
                                  "draw. Use Raster for Play draws the game with Engine Raster and keeps the "
                                  "project's own render graph unchanged.")
                       .arg(QString::fromLatin1(PLAY_START_FILE_NAME), unsupportedRenderer);
        return PlayStartReadStatus::UnsupportedRenderer;
    }
    outError.clear();
    return PlayStartReadStatus::Ok;
}

bool WritePlayStartSettings(const QString& root, const PlayStartSettings& settings, QString& outError)
{
    if (IsValidPlayStartWorld(settings.World) == false || IsValidSpawnKey(settings.Spawn) == false)
    {
        outError = QStringLiteral("Choose a Starting World inside the project and a First Person Player spawn.");
        return false;
    }
    QString error;
    if (WriteEditorFileAtomically(QDir(root).filePath(QString::fromLatin1(PLAY_START_FILE_NAME)),
                                  EncodePlayStartSettings(settings),
                                  error) == false)
    {
        outError = QStringLiteral("Cannot save %1: %2").arg(QString::fromLatin1(PLAY_START_FILE_NAME), error);
        return false;
    }
    outError.clear();
    return true;
}

QList<PlaySpawn> CollectPlaySpawns(const WorldDocument& world)
{
    QList<QJsonObject> entities;
    for (const QJsonValueConstRef value : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (HasWorldFirstPersonPlayer(world, world.GetEntityKey(entity)) == true)
        {
            entities.append(entity);
        }
    }
    const QStringList names = world.GetEntityChoiceNames(entities);
    QList<PlaySpawn> spawns;
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        spawns.append({ .Key = world.GetEntityKey(entities[i]), .Name = names[i] });
    }
    return spawns;
}

QString ChoosePlaySpawn(const QList<PlaySpawn>& spawns, const QString& saved, const QString& selected)
{
    for (const QString& preferred : {saved, selected})
    {
        if (preferred.isEmpty() == false)
        {
            for (const PlaySpawn& spawn : spawns)
            {
                if (spawn.Key == preferred)
                {
                    return preferred;
                }
            }
        }
    }
    return spawns.size() == 1 ? spawns.front().Key : QString();
}
} // namespace ludus::editor
