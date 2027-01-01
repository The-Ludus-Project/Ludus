#include "internal/content_import.h"

#include <ludus/audio/audio_source.h>
#include <ludus/audio/content/definitions.h>
#include <ludus/audio/content/music_score.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>

#include <span>
#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using CS = content::Status;
std::string_view View(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}
QString Text(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

// Inspect only sections touched by this replacement. Pin every peer consulted
// for alignment in the import transaction's final dependency check.
QString CheckScoreReplacement(const audio::content::MusicScore& score,
                              std::string_view root,
                              const content::Catalog& catalog,
                              std::string_view source,
                              const audio::SourceInfo& replacement,
                              QHash<QString, content::Digest>& inoutDependencies)
{
    for (usize i = 0; i < score.SectionCount; ++i)
    {
        const audio::content::MusicSection& section = score.Sections[i];
        bool hasSource = false;
        for (usize j = 0; j < section.LayerCount; ++j)
        {
            hasSource |= section.Layers[j].Source.View() == source;
        }
        if (hasSource == false)
        {
            continue;
        }
        const QString label = Text(score.Id.View()) + QStringLiteral(" / ") + Text(section.Id.View());
        if (replacement.Frames < section.LoopEnd)
        {
            return QStringLiteral("%1 needs at least %2 frames for its loop. Export the full stem and retry.")
                .arg(label)
                .arg(section.LoopEnd);
        }
        for (usize j = 0; j < section.LayerCount; ++j)
        {
            const std::string_view id = section.Layers[j].Source.View();
            if (id == source)
            {
                continue;
            }
            const content::Resource* peerOrNull = catalog.Find(id);
            content::Bytes bytes;
            audio::SourceInfo info;
            if (peerOrNull == nullptr || peerOrNull->Type != content::Kind::AudioSource ||
                content::ReadFile(root, peerOrNull->Path.View(), audio::BROWSER_ENCODED_CAP_BYTES, bytes) != CS::Ok ||
                audio::InspectSource(bytes.Data(),
                                     peerOrNull->Path.View().ends_with(".flac") ? audio::SourceFormat::Flac
                                                                                : audio::SourceFormat::Wav,
                                     info) != audio::Status::Ok)
            {
                return QStringLiteral("Restore %1 in %2 before replacing this stem.").arg(Text(id), label);
            }
            if (audio::content::AreMusicLayersAligned(info, replacement) == false)
            {
                return QStringLiteral("Match %1 in %2. Export %3 frames at %4 Hz with %5 channels.")
                    .arg(Text(id), label)
                    .arg(info.Frames)
                    .arg(info.SampleRate)
                    .arg(info.Channels);
            }
            const QString path = Text(peerOrNull->Path.View());
            const content::Digest digest = content::Hash(bytes.Data());
            if (inoutDependencies.contains(path) == true && inoutDependencies.value(path) != digest)
            {
                return QStringLiteral("A stem changed during validation. Refresh and retry.");
            }
            inoutDependencies.insert(path, digest);
        }
    }
    return {};
}

/// Share of the progress bar each ContentImportStage starts at, plus the end. Validation visits every dependent
/// definition and dominates the import; reading and publication are single bounded file operations.
constexpr double STAGE_STARTS[CONTENT_IMPORT_STAGE_COUNT + 1] = {0.0, 0.02, 0.15, 0.7, 0.85, 1.0};
} // namespace

double GetContentImportFraction(const ContentImportProgress& progress) noexcept
{
    const usize stage = static_cast<usize>(progress.Stage);
    if (stage >= CONTENT_IMPORT_STAGE_COUNT)
    {
        return 1.0;
    }
    const double start = STAGE_STARTS[stage];
    const double end = STAGE_STARTS[stage + 1];
    const double steps = progress.TotalSteps == 0
                             ? 0.0
                             : static_cast<double>(progress.CompletedSteps) / static_cast<double>(progress.TotalSteps);
    return start + (end - start) * (steps < 1.0 ? steps : 1.0);
}

// Reuses Content's bounded codecs, dependency validation and compare-and-swap
// saves. Immutable candidates adapt the publication contract in
// docs/architecture/content-resources.md, "Saving and replacing content".
ContentImportResult ImportAudioSource(const ContentImportSource& source,
                                      ContentImportGate& gate,
                                      const content::Digest* expectedCatalog,
                                      ContentImportHooks hooks)
{
    const auto& root = source.Root;
    const auto& file = source.File;
    const auto& id = source.Id;
    const auto rootBytes = root.toUtf8(), idBytes = id.toUtf8();
    const auto rootView = View(rootBytes), idView = View(idBytes);
    const auto cancelled = [&]() {
        if (hooks.Cancelled != nullptr && hooks.Cancelled(hooks.Context))
        {
            (void)gate.Cancel();
        }
        return gate.Cancelled();
    };
    const auto failed = [](CS status, const QString& message) {
        return ContentImportResult{ .Status = status, .Message = message };
    };
    if (cancelled())
    {
        return failed(CS::Cancelled, QStringLiteral("Import cancelled before publication."));
    }
    if (content::ValidId(idView) == false)
    {
        return failed(CS::Invalid, QStringLiteral("Use a stable lowercase resource ID, with digits, slash or hyphen."));
    }
    gate.ReportProgress({ .Stage = ContentImportStage::Reading, .CompletedSteps = 0, .TotalSteps = 1 });
    QString suffix = QFileInfo(file).suffix().toLower();
#if !defined(Q_OS_WASM)
    const bool isVorbis = suffix == QStringLiteral("ogg");
    if (isVorbis == true)
    {
        suffix = QStringLiteral("wav");
    }
#endif
    if (suffix != QStringLiteral("wav") && suffix != QStringLiteral("flac"))
    {
#if defined(Q_OS_WASM)
        return failed(CS::Unsupported, QStringLiteral("Choose a WAV or FLAC source."));
#else
        return failed(CS::Unsupported, QStringLiteral("Choose WAV, FLAC or 48 kHz stereo Ogg Vorbis (.ogg)."));
#endif
    }
    QFile input(file);
    if (input.open(QIODevice::ReadOnly) == false || input.size() <= 0 ||
        static_cast<uint64>(input.size()) > audio::BROWSER_ENCODED_CAP_BYTES)
    {
        return failed(CS::IoError, QStringLiteral("Cannot read source, or it exceeds the encoded audio limit."));
    }
    const auto readCap = static_cast<int64>(audio::BROWSER_ENCODED_CAP_BYTES) + 1;
    const QByteArray data = input.read(readCap);
    if (static_cast<uint64>(data.size()) > audio::BROWSER_ENCODED_CAP_BYTES)
    {
        return failed(CS::Limit, QStringLiteral("Source exceeds the encoded audio limit."));
    }
    if (data.size() != input.size())
    {
        return failed(CS::Conflict, QStringLiteral("Source changed during reading; retry the import."));
    }
    QByteArray artifact = data;
#if !defined(Q_OS_WASM)
    uint64 vorbisFrames = 0;
    if (isVorbis == true)
    {
        const ContentImportResult conversion = ConvertVorbis(data, gate, hooks, artifact, vorbisFrames);
        if (conversion.Status != CS::Ok)
        {
            return conversion;
        }
    }
#endif
    const std::span<const uint8> encoded(reinterpret_cast<const uint8*>(artifact.constData()),
                                         static_cast<usize>(artifact.size()));
    audio::SourceInfo info;
    const audio::SourceFormat format =
        suffix == QStringLiteral("flac") ? audio::SourceFormat::Flac : audio::SourceFormat::Wav;
    if (audio::InspectSource(encoded, format, info) != audio::Status::Ok)
    {
        return failed(CS::Invalid, QStringLiteral("Source decoding failed; the last valid artifact is retained."));
    }
#if !defined(Q_OS_WASM)
    if (isVorbis == true &&
        (info.Frames != vorbisFrames || info.Channels != 2 || info.SampleRate != VORBIS_IMPORT_RATE))
    {
        return failed(CS::Invalid,
                      QStringLiteral("Vorbis expected %1 stereo frames at 48000 Hz. Decoded %2 frames "
                                     "at %3 Hz with %4 channels. Export a full-length WAV or FLAC.")
                          .arg(vorbisFrames)
                          .arg(info.Frames)
                          .arg(info.SampleRate)
                          .arg(info.Channels));
    }
#endif
    gate.ReportProgress({ .Stage = ContentImportStage::Reading, .CompletedSteps = 1, .TotalSteps = 1 });
    content::Bytes oldCatalog;
    auto status = content::ReadFile(rootView, "catalog.json", content::MAX_DOCUMENT_BYTES, oldCatalog);
    const bool fresh = status == CS::NotFound;
    content::Catalog catalog;
    content::Diagnostic diagnostic;
    if (fresh == false && (status != CS::Ok || catalog.Read(oldCatalog.String(), diagnostic) != CS::Ok))
    {
        return failed(status == CS::Ok ? CS::Invalid : status,
                      QStringLiteral("Catalog is unreadable or invalid; it has not been replaced."));
    }
    const auto catalogDigest = content::Hash(oldCatalog.Data());
    if (expectedCatalog != nullptr && (fresh || catalogDigest != *expectedCatalog))
    {
        return failed(CS::Conflict, QStringLiteral("Catalog changed since browsing; refresh before importing."));
    }
    const auto* existing = catalog.Find(idView);
    if (existing != nullptr && existing->Type != content::Kind::AudioSource)
    {
        return failed(CS::Conflict, QStringLiteral("This ID belongs to a different resource kind."));
    }
    QHash<QString, content::Digest> dependencies;
    uint32 dependentCount = 0;
    for (const content::Resource& dependent : catalog.Entries())
    {
        dependentCount += dependent.Type == content::Kind::Sound || dependent.Type == content::Kind::Music ? 1 : 0;
    }
    uint32 validatedCount = 0;
    gate.ReportProgress(
        { .Stage = ContentImportStage::Validating, .CompletedSteps = validatedCount, .TotalSteps = dependentCount });
    for (const auto& dependent : catalog.Entries())
    {
        if (cancelled())
        {
            return failed(CS::Cancelled, QStringLiteral("Import cancelled during validation."));
        }
        if (dependent.Type != content::Kind::Sound && dependent.Type != content::Kind::Music)
        {
            continue;
        }
        gate.ReportProgress(
        {
            .Stage = ContentImportStage::Validating,
            .CompletedSteps = ++validatedCount,
            .TotalSteps = dependentCount,
        });
        content::Bytes document;
        status = content::ReadFile(rootView, dependent.Path.View(), content::MAX_DOCUMENT_BYTES, document);
        if (status != CS::Ok)
        {
            return failed(status, QStringLiteral("Cannot validate dependency: ") + Text(dependent.Id.View()));
        }
        dependencies.insert(Text(dependent.Path.View()), content::Hash(document.Data()));
        audio::content::Loop loop;
        bool references = false;
        audio::content::Sound sound;
        if (dependent.Type == content::Kind::Music)
        {
            if (audio::content::IsDynamicMusicDocument(document.String()) == true)
            {
                audio::content::MusicScore score;
                if (audio::content::ReadMusicScore(document.String(), score, diagnostic) != CS::Ok ||
                    score.Id.View() != dependent.Id.View())
                {
                    return failed(CS::Invalid,
                                  QStringLiteral("Repair %1 in score %2 and retry.")
                                      .arg(QString::fromUtf8(diagnostic.Field), Text(dependent.Id.View())));
                }
                const QString reason = CheckScoreReplacement(score, rootView, catalog, idView, info, dependencies);
                if (reason.isEmpty() == false)
                {
                    return failed(CS::Invalid, reason);
                }
                continue;
            }
            audio::content::Music music;
            if (audio::content::ReadMusic(document.String(), music, diagnostic) != CS::Ok ||
                music.Id.View() != dependent.Id.View())
            {
                return failed(CS::Invalid, QStringLiteral("Invalid music definition: ") + Text(dependent.Id.View()));
            }
            references = music.Source.View() == idView;
            loop = music.Region;
        }
        else
        {
            if (audio::content::ReadSound(document.String(), sound, diagnostic) != CS::Ok ||
                sound.Id.View() != dependent.Id.View())
            {
                return failed(CS::Invalid, QStringLiteral("Invalid sound definition: ") + Text(dependent.Id.View()));
            }
            loop = sound.Region;
            for (usize index = 0; index < sound.VariationCount; ++index)
            {
                references |= sound.Variations[index].View() == idView;
            }
            if (references && loop.Enabled)
            {
                for (usize index = 0; index < sound.VariationCount; ++index)
                {
                    if (cancelled())
                    {
                        return failed(CS::Cancelled, QStringLiteral("Import cancelled during dependency validation."));
                    }
                    if (sound.Variations[index].View() == idView)
                    {
                        continue;
                    }
                    const auto* other = catalog.Find(sound.Variations[index].View());
                    content::Bytes otherBytes;
                    audio::SourceInfo otherInfo;
                    if (other == nullptr ||
                        content::ReadFile(rootView, other->Path.View(), audio::BROWSER_ENCODED_CAP_BYTES, otherBytes) !=
                            CS::Ok ||
                        audio::InspectSource(otherBytes.Data(),
                                             other->Path.View().ends_with(".flac") ? audio::SourceFormat::Flac
                                                                                   : audio::SourceFormat::Wav,
                                             otherInfo) != audio::Status::Ok ||
                        otherInfo.SampleRate != info.SampleRate)
                    {
                        return failed(CS::Invalid, QStringLiteral("Loop variations need matching sample rates."));
                    }
                    const auto path = Text(other->Path.View());
                    const auto digest = content::Hash(otherBytes.Data());
                    if (dependencies.contains(path) && dependencies.value(path) != digest)
                    {
                        return failed(CS::Conflict, QStringLiteral("Dependency changed during validation; retry."));
                    }
                    dependencies.insert(path, digest);
                }
            }
        }
        if (references && loop.Enabled && loop.End > info.Frames)
        {
            const QString activeSourceNote =
                existing == nullptr ? QString() : QStringLiteral(" The active source stays in use.");
            return
            {
                .Status = CS::Invalid,
                .Message = QStringLiteral("Dependency validation failed for %1. The replacement has %2 frames at "
                                          "%3 Hz. The saved loop in %4 ends at frame %5.%6")
                               .arg(Text(idView))
                               .arg(info.Frames)
                               .arg(info.SampleRate)
                               .arg(Text(dependent.Id.View()))
                               .arg(loop.End)
                               .arg(activeSourceNote),
                .ReplacementGuidance =
                    QStringLiteral("Choose a replacement with at least %1 frames to keep the saved loop.")
                        .arg(loop.End),
            };
        }
    }
    // Key the actual runtime bytes. An identical WAV can share the artifact
    // whether supplied directly or decoded from the rechecked Ogg snapshot.
    content::Hasher key;
    constexpr std::string_view PROFILE = "ludus-audio-copy-v1/native/";
    (void)key.Add({reinterpret_cast<const uint8*>(PROFILE.data()), PROFILE.size()});
    const auto formatBytes = suffix.toLatin1();
    (void)key.Add({reinterpret_cast<const uint8*>(formatBytes.constData()), static_cast<usize>(formatBytes.size())});
    (void)key.Add(encoded);
    const auto digest = key.Finish();
    const auto hex = QByteArray(reinterpret_cast<const char*>(digest.Data), 32).toHex();
    const auto relative = QStringLiteral("sources/") + QString::fromLatin1(hex) + QLatin1Char('.') + suffix;
    const auto relativeBytes = relative.toUtf8();
    content::Resource resource;
    (void)resource.Id.Set(idView);
    (void)resource.Path.Set(View(relativeBytes));
    resource.Type = content::Kind::AudioSource;
    content::Catalog nextCatalog;
    for (const auto& entry : catalog.Entries())
    {
        if (entry.Id.View() != idView)
        {
            status = nextCatalog.Put(entry);
            if (status != CS::Ok)
            {
                return failed(status, QStringLiteral("Cannot prepare candidate catalog."));
            }
        }
    }
    content::Bytes next;
    status = nextCatalog.Put(resource);
    if (status == CS::Ok)
    {
        status = nextCatalog.Write(next);
    }
    if (status != CS::Ok)
    {
        return failed(status, QStringLiteral("Cannot prepare candidate catalog within content limits."));
    }
    if (hooks.BeforePublish != nullptr)
    {
        hooks.BeforePublish(hooks.Context);
    }
    // Revalidate every consulted dependency and the source snapshot before the
    // publication boundary. SaveFile still supplies the final catalog CAS.
    uint32 checkedCount = 0;
    const uint32 checkCount = static_cast<uint32>(dependencies.size()) + 1;
    gate.ReportProgress(
        { .Stage = ContentImportStage::Checking, .CompletedSteps = checkedCount, .TotalSteps = checkCount });
    QFile currentInput(file);
    if (currentInput.open(QIODevice::ReadOnly) == false || currentInput.size() != data.size() ||
        currentInput.read(readCap) != data)
    {
        return failed(CS::Conflict, QStringLiteral("Source changed during validation; retry."));
    }
    gate.ReportProgress(
        { .Stage = ContentImportStage::Checking, .CompletedSteps = ++checkedCount, .TotalSteps = checkCount });
    for (auto dependency = dependencies.constBegin(); dependency != dependencies.constEnd(); ++dependency)
    {
        if (cancelled())
        {
            return failed(CS::Cancelled, QStringLiteral("Import cancelled during revision checks."));
        }
        gate.ReportProgress(
            { .Stage = ContentImportStage::Checking, .CompletedSteps = ++checkedCount, .TotalSteps = checkCount });
        content::Bytes current;
        const auto path = dependency.key().toUtf8();
        if (content::ReadFile(rootView, View(path), audio::BROWSER_ENCODED_CAP_BYTES, current) != CS::Ok ||
            content::Hash(current.Data()) != dependency.value())
        {
            return failed(CS::Conflict, QStringLiteral("Dependency changed during validation; refresh and retry."));
        }
    }
    if (cancelled() || gate.Publish() == false)
    {
        return failed(CS::Cancelled, QStringLiteral("Import cancelled before publication."));
    }
    constexpr uint32 PUBLICATION_STEPS = 2;
    gate.ReportProgress(
        { .Stage = ContentImportStage::Publishing, .CompletedSteps = 0, .TotalSteps = PUBLICATION_STEPS });
    if (QDir().mkpath(root + QStringLiteral("/sources")) == false)
    {
        return failed(CS::IoError, QStringLiteral("Cannot create the content source directory."));
    }
    status = content::SaveFile(rootView, resource.Path.View(), encoded, nullptr);
    if (status == CS::Conflict)
    {
        content::Bytes candidate;
        if (content::ReadFile(rootView, resource.Path.View(), audio::BROWSER_ENCODED_CAP_BYTES, candidate) == CS::Ok &&
            content::Hash(candidate.Data()) == content::Hash(encoded))
        {
            status = CS::Ok;
        }
    }
    if (status != CS::Ok)
    {
        return failed(status, QStringLiteral("Candidate publication failed; the old catalog is retained."));
    }
    gate.ReportProgress(
        { .Stage = ContentImportStage::Publishing, .CompletedSteps = 1, .TotalSteps = PUBLICATION_STEPS });
    status = content::SaveFile(rootView, "catalog.json", next.Data(), fresh ? nullptr : &catalogDigest);
    if (status != CS::Ok)
    {
        return {status,
                QStringLiteral("Catalog publication failed; the old version is retained. Unreferenced candidate: ") +
                    relative,
                relative};
    }
    gate.ReportProgress(
    {
        .Stage = ContentImportStage::Publishing,
        .CompletedSteps = PUBLICATION_STEPS,
        .TotalSteps = PUBLICATION_STEPS,
    });
    return {CS::Ok, QStringLiteral("Imported source; stable ID retained: ") + id, relative};
}
} // namespace ludus::editor
