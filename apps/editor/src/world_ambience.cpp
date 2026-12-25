#include "internal/world_ambience.h"

#include "internal/world_ambience_zones.h"

#include <ludus/foundation/base/types.h>

#include <ludus/audio/audio_source.h>
#include <ludus/audio/content/definitions.h>
#include <ludus/content/content.h>
#include <ludus/content/limits.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QList>
#include <QTemporaryDir>

#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace ambience = content::ambience;

std::string_view ViewBytes(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<foundation::usize>(bytes.size())};
}

QByteArrayView GetView(const content::Bytes& bytes)
{
    return {bytes.String().data(), static_cast<qsizetype>(bytes.String().size())};
}

bool ReadCatalog(const QByteArray& directory, content::Catalog& outCatalog)
{
    content::Bytes bytes;
    content::Diagnostic diagnostic;
    return QFileInfo(QString::fromUtf8(directory)).isSymLink() == false &&
           content::ReadFile(ViewBytes(directory), "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) ==
               content::Status::Ok &&
           outCatalog.Read(bytes.String(), diagnostic) == content::Status::Ok;
}

/// One loop to stage, and the text that names what plays it in an error.
struct CueRequest final
{
    QString Cue;
    QString Owner;
};

/// A cue's catalog entries and bytes, checked for looping stereo playback.
struct CueFiles final
{
    content::Resource Track;
    content::Resource Source;
    content::Bytes Definition;
    content::Bytes Encoded;
    bool IsFlac = false;
};

/// Read a cue. A failure names what to repair.
bool ReadCue(const QByteArray& directory,
             const content::Catalog& catalog,
             const CueRequest& request,
             CueFiles& outFiles,
             QString& outError)
{
    const std::string_view path = ViewBytes(directory);
    const QByteArray id = request.Cue.toUtf8();
    const content::Resource* musicOrNull = catalog.Find(ViewBytes(id));
    audio::content::Music music;
    content::Diagnostic diagnostic;
    if (musicOrNull == nullptr || musicOrNull->Type != content::Kind::Music ||
        content::ReadFile(path, musicOrNull->Path.View(), content::MAX_DOCUMENT_BYTES, outFiles.Definition) !=
            content::Status::Ok ||
        audio::content::ReadMusic(outFiles.Definition.String(), music, diagnostic) != content::Status::Ok ||
        music.Id.View() != ViewBytes(id) || music.Region.Enabled == false ||
        (music.Bus.View() != "music" && music.Bus.View() != "master" && music.Bus.View() != "sfx"))
    {
        outError = QStringLiteral("Cannot play %1. Choose a saved looping music ID on music, master or sfx in Audio "
                                  "content.")
                       .arg(request.Owner);
        return false;
    }
    const content::Resource* sourceOrNull = catalog.Find(music.Source.View());
    audio::SourceInfo info;
    outFiles.IsFlac = sourceOrNull != nullptr && sourceOrNull->Path.View().ends_with(".flac");
    if (sourceOrNull == nullptr || sourceOrNull->Type != content::Kind::AudioSource ||
        content::ReadFile(path, sourceOrNull->Path.View(), content::MAX_SAVE_BYTES, outFiles.Encoded) !=
            content::Status::Ok ||
        audio::InspectSource(outFiles.Encoded.Data(),
                             outFiles.IsFlac == true ? audio::SourceFormat::Flac : audio::SourceFormat::Wav,
                             info) != audio::Status::Ok ||
        info.Channels != 2 || music.Region.End > info.Frames)
    {
        outError = QStringLiteral("%1 needs %2. Import a stereo WAV or FLAC of at most %3 bytes and set loop points "
                                  "inside the recording.")
                       .arg(request.Owner, QString::fromUtf8(music.Source.Data))
                       .arg(content::MAX_SAVE_BYTES);
        return false;
    }
    outFiles.Track = *musicOrNull;
    outFiles.Source = *sourceOrNull;
    return true;
}

/// Whether an existing revision holds exactly the files of a new one.
bool HasEqualFiles(const QDir& expected, const QDir& existing)
{
    const QStringList names = expected.entryList(QDir::Files | QDir::Hidden, QDir::Name);
    if (existing.entryList(QDir::Files | QDir::Hidden, QDir::Name) != names)
    {
        return false;
    }
    for (const QString& name : names)
    {
        const QByteArray file = name.toUtf8();
        content::Bytes first;
        content::Bytes second;
        if (content::ReadFile(ViewBytes(expected.path().toUtf8()), ViewBytes(file), content::MAX_SAVE_BYTES, first) !=
                content::Status::Ok ||
            content::ReadFile(ViewBytes(existing.path().toUtf8()), ViewBytes(file), content::MAX_SAVE_BYTES, second) !=
                content::Status::Ok ||
            first.String() != second.String())
        {
            return false;
        }
    }
    return true;
}

/// Copies cues into one immutable revision beside a snapshot, one recording in memory at a time.
class CueStaging final
{
public:
    explicit CueStaging(const QString& destination)
        : mTarget(QFileInfo(destination).dir()), mDirectory(mTarget.filePath(QStringLiteral("ambience-XXXXXX")))
    {
    }

    [[nodiscard]] bool Add(const CueFiles& files)
    {
        const QString suffix = mCount == 0 ? QString() : QStringLiteral("-%1").arg(mCount);
        ++mCount;
        content::Resource track = files.Track;
        content::Resource source = files.Source;
        const QByteArray trackPath = QStringLiteral("music%1.json").arg(suffix).toUtf8();
        const QByteArray sourcePath =
            QStringLiteral("loop%1.%2").arg(suffix, files.IsFlac == true ? "flac"_L1 : "wav"_L1).toUtf8();
        if (track.Path.Set(ViewBytes(trackPath)) == false || source.Path.Set(ViewBytes(sourcePath)) == false ||
            mCatalog.Put(track) != content::Status::Ok || save(track.Path.View(), files.Definition) == false)
        {
            return false;
        }
        // Two cues may loop different parts of one recording.
        return mCatalog.Find(source.Id.View()) != nullptr ||
               (mCatalog.Put(source) == content::Status::Ok && save(source.Path.View(), files.Encoded) == true);
    }

    [[nodiscard]] bool Publish(QString& outRevision)
    {
        content::Bytes catalog;
        if (mCatalog.Write(catalog) != content::Status::Ok || save("catalog.json", catalog) == false)
        {
            return false;
        }
        const QString revision = QString::fromLatin1(mHash.result().toHex());
        const QString path = mTarget.filePath(QStringLiteral("ambience-") + revision);
        const QFileInfo existing(path);
        if (existing.isSymLink() == true)
        {
            return false;
        }
        // A revision never changes, so a snapshot that is playing keeps its files.
        if (existing.exists() == true)
        {
            if (HasEqualFiles(QDir(mDirectory.path()), QDir(path)) == false)
            {
                return false;
            }
        }
        else if (QDir().rename(mDirectory.path(), path) == false)
        {
            return false;
        }
        else
        {
            mDirectory.setAutoRemove(false);
        }
        outRevision = revision;
        return true;
    }

private:
    [[nodiscard]] bool save(std::string_view name, const content::Bytes& bytes)
    {
        mHash.addData(QByteArrayView(name.data(), static_cast<qsizetype>(name.size())));
        mHash.addData(QCryptographicHash::hash(GetView(bytes), QCryptographicHash::Sha256));
        const QByteArray directory = mDirectory.path().toUtf8();
        return mDirectory.isValid() == true &&
               content::SaveFile(ViewBytes(directory), name, bytes.Data(), nullptr) == content::Status::Ok;
    }

    QDir mTarget;
    QTemporaryDir mDirectory;
    content::Catalog mCatalog;
    QCryptographicHash mHash{QCryptographicHash::Sha256};
    foundation::uint32 mCount = 0;
};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the project read from, then the folder written to.
bool StageCues(const QString& root,
               const QString& destination,
               const QList<CueRequest>& requests,
               // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the error comes last, as in every Editor call.
               QString& outRevision,
               QString& outError)
{
    const QByteArray directory = QDir(root).filePath(QStringLiteral("content")).toUtf8();
    content::Catalog catalog;
    if (ReadCatalog(directory, catalog) == false)
    {
        outError = QStringLiteral("%1 needs content/catalog.json. Save the music in Audio content and retry Play.")
                       .arg(requests.first().Owner);
        return false;
    }
    const QString stagingError =
        QStringLiteral("Cannot stage %1. Prepare the World in a new writable directory with enough space.");
    CueStaging staging(destination);
    for (const CueRequest& request : requests)
    {
        CueFiles files;
        if (ReadCue(directory, catalog, request, files, outError) == false)
        {
            return false;
        }
        if (staging.Add(files) == false)
        {
            outError = stagingError.arg(request.Owner);
            return false;
        }
    }
    if (staging.Publish(outRevision) == false)
    {
        outError = stagingError.arg(requests.first().Owner);
        return false;
    }
    return true;
}
} // namespace

bool StageWorldAmbience(const QString& root, const QString& destination, QJsonObject& inoutBinding, QString& outError)
{
    const QString cue = inoutBinding.value("cue"_L1).toString();
    QString revision;
    if (StageCues(root, destination, {{cue, QStringLiteral("Ambience %1").arg(cue)}}, revision, outError) == false)
    {
        return false;
    }
    inoutBinding.insert("revision"_L1, revision);
    return true;
}

bool StageWorldAmbienceZones(const QString& root,
                             const QString& destination,
                             const QJsonObject& world,
                             QJsonObject& outZones,
                             QStringList& outWarnings,
                             QString& outError)
{
    ambience::AmbienceZones zones;
    if (TryReadWorldAmbienceZones(world, zones, outError) == false)
    {
        return false;
    }
    QList<CueRequest> requests;
    QStringList cues;
    QStringList unbound;
    for (const ambience::AmbienceZone& zone : zones.Zones)
    {
        const QString name = QString::fromUtf8(zone.Name.GetView());
        const QString cue = QString::fromUtf8(zone.Cue.View());
        if (zone.IsHeard() == false)
        {
            if (zone.IsEnabled == true)
            {
                unbound.append(QStringLiteral("“%1”").arg(name));
            }
            continue;
        }
        // A silent zone needs no files, and zones may share a cue.
        if (cue.isEmpty() == false && cues.contains(cue) == false)
        {
            cues.append(cue);
            requests.append({cue, QStringLiteral("Ambience zone “%1” with %2").arg(name, cue)});
        }
    }
    if (unbound.isEmpty() == false)
    {
        outWarnings.append(QStringLiteral("Ambience zones without a cue are not heard: %1. Bind a cue or mark them "
                                          "silent in Environment > Ambience Zones.")
                               .arg(unbound.join(QStringLiteral(", "))));
    }
    outZones = {};
    if (requests.isEmpty() == true)
    {
        return true;
    }
    QString revision;
    QJsonObject document;
    if (StageCues(root, destination, requests, revision, outError) == false ||
        TryWriteWorldAmbienceZones(zones, ambience::AmbienceDocumentKind::Prepared, document, outError) == false)
    {
        return false;
    }
    outZones = {{"revision"_L1, revision}, {"solarHour"_L1, GetWorldAmbienceHour(world)}, {"document"_L1, document}};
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
    content::Catalog catalog;
    if (ReadCatalog(directory, catalog) == false)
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
