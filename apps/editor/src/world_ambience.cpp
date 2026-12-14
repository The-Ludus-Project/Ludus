#include "internal/world_ambience.h"

#include <ludus/foundation/base/types.h>

#include <ludus/audio/audio_source.h>
#include <ludus/audio/content/definitions.h>
#include <ludus/content/content.h>
#include <ludus/content/limits.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;

std::string_view ViewBytes(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<foundation::usize>(bytes.size())};
}

QByteArrayView GetView(const content::Bytes& bytes)
{
    return {bytes.String().data(), static_cast<qsizetype>(bytes.String().size())};
}

bool StageFile(const QByteArray& directory, std::string_view name, const content::Bytes& bytes, bool isExisting)
{
    if (isExisting == false)
    {
        return content::SaveFile(ViewBytes(directory), name, bytes.Data(), nullptr) == content::Status::Ok;
    }
    content::Bytes previous;
    return content::ReadFile(ViewBytes(directory), name, content::MAX_SAVE_BYTES, previous) == content::Status::Ok &&
           previous.String() == bytes.String();
}
} // namespace

bool StageWorldAmbience(const QString& root, const QString& destination, QJsonObject& inoutBinding, QString& outError)
{
    const QString cue = inoutBinding.value("cue"_L1).toString();
    const QByteArray id = cue.toUtf8();
    const QByteArray directory = QDir(root).filePath(QStringLiteral("content")).toUtf8();
    const std::string_view path = ViewBytes(directory);
    content::Catalog catalog;
    content::Bytes bytes;
    content::Diagnostic diagnostic;
    if (QFileInfo(QString::fromUtf8(directory)).isSymLink() == true ||
        content::ReadFile(path, "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) != content::Status::Ok ||
        catalog.Read(bytes.String(), diagnostic) != content::Status::Ok)
    {
        outError =
            QStringLiteral("Ambience %1 needs content/catalog.json. Save the music in Audio content and retry Play.")
                .arg(cue);
        return false;
    }
    const content::Resource* musicOrNull = catalog.Find(ViewBytes(id));
    audio::content::Music music;
    content::Bytes definition;
    if (musicOrNull == nullptr || musicOrNull->Type != content::Kind::Music ||
        content::ReadFile(path, musicOrNull->Path.View(), content::MAX_DOCUMENT_BYTES, definition) !=
            content::Status::Ok ||
        audio::content::ReadMusic(definition.String(), music, diagnostic) != content::Status::Ok ||
        music.Id.View() != ViewBytes(id) || music.Region.Enabled == false ||
        (music.Bus.View() != "music" && music.Bus.View() != "master" && music.Bus.View() != "sfx"))
    {
        outError =
            QStringLiteral(
                "Cannot play ambience %1. Choose a saved looping music ID on music, master or sfx in Audio content.")
                .arg(cue);
        return false;
    }
    const content::Resource* sourceOrNull = catalog.Find(music.Source.View());
    content::Bytes encoded;
    audio::SourceInfo info;
    const bool isFlac = sourceOrNull != nullptr && sourceOrNull->Path.View().ends_with(".flac");
    if (sourceOrNull == nullptr || sourceOrNull->Type != content::Kind::AudioSource ||
        content::ReadFile(path, sourceOrNull->Path.View(), content::MAX_SAVE_BYTES, encoded) != content::Status::Ok ||
        audio::InspectSource(encoded.Data(),
                             isFlac == true ? audio::SourceFormat::Flac : audio::SourceFormat::Wav,
                             info) != audio::Status::Ok ||
        info.Channels != 2 || music.Region.End > info.Frames)
    {
        outError = QStringLiteral("Ambience %1 needs %2. Import a stereo WAV or FLAC of at most %3 bytes and set loop "
                                  "points inside the recording.")
                       .arg(cue, QString::fromUtf8(music.Source.Data))
                       .arg(content::MAX_SAVE_BYTES);
        return false;
    }

    // Publish immutable revisions so that a rejected replacement cannot overwrite files in use.
    content::Resource track = *musicOrNull;
    content::Resource source = *sourceOrNull;
    content::Catalog subset;
    if (track.Path.Set("music.json") == false || source.Path.Set(isFlac == true ? "loop.flac" : "loop.wav") == false ||
        subset.Put(track) != content::Status::Ok || subset.Put(source) != content::Status::Ok ||
        subset.Write(bytes) != content::Status::Ok)
    {
        outError =
            QStringLiteral("Cannot prepare ambience %1. Check the music and source IDs and free memory.").arg(cue);
        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QCryptographicHash::hash(GetView(bytes), QCryptographicHash::Sha256));
    hash.addData(QCryptographicHash::hash(GetView(definition), QCryptographicHash::Sha256));
    hash.addData(GetView(encoded));
    const QString revision = QString::fromLatin1(hash.result().toHex());
    const QString finalPath = QFileInfo(destination).dir().filePath(QStringLiteral("ambience-") + revision);
    const bool isExisting = QFileInfo::exists(finalPath);
    QTemporaryDir staging(finalPath + QStringLiteral(".XXXXXX"));
    const QByteArray output = (isExisting == true ? finalPath : staging.path()).toUtf8();
    if (staging.isValid() == false || QFileInfo(finalPath).isSymLink() == true ||
        StageFile(output, "catalog.json", bytes, isExisting) == false ||
        StageFile(output, track.Path.View(), definition, isExisting) == false ||
        StageFile(output, source.Path.View(), encoded, isExisting) == false ||
        (isExisting == false && QDir().rename(staging.path(), finalPath) == false))
    {
        outError =
            QStringLiteral("Cannot stage ambience %1. Prepare the World in a new writable directory with enough space.")
                .arg(cue);
        return false;
    }
    if (isExisting == false)
    {
        staging.setAutoRemove(false);
    }
    inoutBinding.insert("revision"_L1, revision);
    return true;
}
QStringList ListWorldAmbienceMusicIds(const QString& projectRoot)
{
    QStringList ids;
    if (projectRoot.isEmpty() == true)
    {
        return ids;
    }
    const QByteArray directory = QDir(projectRoot).filePath(QStringLiteral("content")).toUtf8();
    const std::string_view path = ViewBytes(directory);
    content::Catalog catalog;
    content::Bytes bytes;
    content::Diagnostic diagnostic;
    if (QFileInfo(QString::fromUtf8(directory)).isSymLink() == true ||
        content::ReadFile(path, "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) != content::Status::Ok ||
        catalog.Read(bytes.String(), diagnostic) != content::Status::Ok)
    {
        return ids;
    }
    for (const content::Resource& resource : catalog.Entries())
    {
        if (resource.Type == content::Kind::Music)
        {
            ids.append(QString::fromUtf8(resource.Id.View()));
        }
    }
    return ids;
}
} // namespace ludus::editor
