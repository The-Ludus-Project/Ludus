#include "internal/content_import.h"

#include <ludus/audio/audio_source.h>
#include <ludus/audio/source_import/source_replacement.h>

#include <QByteArray>
#include <QFile>
#include <QFileInfo>

#include <span>
#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using CS = content::Status;
namespace source_import = audio::source_import;
/// One byte past the limit, so a growing file is detected.
constexpr int64 SOURCE_READ_CAP = static_cast<int64>(audio::BROWSER_ENCODED_CAP_BYTES) + 1;
std::string_view View(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}
QString Text(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

struct ImportContext final
{
    const QString& File;
    const QByteArray& Snapshot;
    ContentImportGate& Gate;
    const ContentImportHooks& Hooks;
};

bool IsCancelled(void* contextOrNull) noexcept
{
    const ImportContext& context = *static_cast<const ImportContext*>(contextOrNull);
    if (context.Hooks.Cancelled != nullptr && context.Hooks.Cancelled(context.Hooks.Context) == true)
    {
        (void)context.Gate.Cancel();
    }
    return context.Gate.Cancelled();
}

void ReportProgress(void* contextOrNull, const source_import::ImportProgress& progress) noexcept
{
    ContentImportStage stage = ContentImportStage::Reading;
    switch (progress.Stage)
    {
        case source_import::ImportStage::Reading:
        case source_import::ImportStage::Resolving:
        case source_import::ImportStage::Rendering:
            break;
        case source_import::ImportStage::Validating:
            stage = ContentImportStage::Validating;
            break;
        case source_import::ImportStage::Checking:
            stage = ContentImportStage::Checking;
            break;
        case source_import::ImportStage::Publishing:
            stage = ContentImportStage::Publishing;
            break;
    }
    static_cast<const ImportContext*>(contextOrNull)
        ->Gate.ReportProgress(
            { .Stage = stage, .CompletedSteps = progress.CompletedSteps, .TotalSteps = progress.TotalSteps });
}

source_import::ImportOutcome RecheckSource(void* contextOrNull) noexcept
{
    const ImportContext& context = *static_cast<const ImportContext*>(contextOrNull);
    if (context.Hooks.BeforePublish != nullptr)
    {
        context.Hooks.BeforePublish(context.Hooks.Context);
    }
    source_import::ImportOutcome outcome;
    QFile current(context.File);
    if (current.open(QIODevice::ReadOnly) == false || current.size() != context.Snapshot.size() ||
        current.read(SOURCE_READ_CAP) != context.Snapshot)
    {
        outcome.Result = CS::Conflict;
        outcome.Stage = source_import::ImportStage::Checking;
        outcome.Message.Append("Source changed during validation; retry.");
    }
    return outcome;
}

bool TryBeginPublication(void* contextOrNull) noexcept
{
    return static_cast<const ImportContext*>(contextOrNull)->Gate.Publish();
}

ContentImportResult ConvertOutcome(const source_import::ImportOutcome& outcome)
{
    return
    {
        .Status = outcome.Result,
        .Message = Text(outcome.Message.GetView()),
        .CandidatePath = Text(outcome.Candidate.View()),
        .ReplacementGuidance = Text(outcome.Guidance.GetView()),
    };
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

// Qt supplies the source bytes and progress. SourceReplacement owns dependency
// validation and publication, which headless tools share.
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
    const auto failed = [](CS status, const QString& message) {
        return ContentImportResult{ .Status = status, .Message = message };
    };
    QByteArray data;
    ImportContext context{ .File = file, .Snapshot = data, .Gate = gate, .Hooks = hooks };
    if (IsCancelled(&context) == true)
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
    data = input.read(SOURCE_READ_CAP);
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
    source_import::ImportCallbacks callbacks;
    callbacks.ContextOrNull = &context;
    callbacks.IsCancelledOrNull = IsCancelled;
    callbacks.ReportProgressOrNull = ReportProgress;
    callbacks.RecheckInputsOrNull = RecheckSource;
    callbacks.TryBeginPublicationOrNull = TryBeginPublication;
    source_import::SourceReplacement replacement;
    source_import::ImportOutcome outcome =
        replacement.Begin(rootView, idView, source_import::SourceOrigin::File, expectedCatalog);
    if (outcome.Result == CS::Ok)
    {
        outcome = replacement.Validate(info, callbacks);
    }
    if (outcome.Result != CS::Ok)
    {
        return ConvertOutcome(outcome);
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
    source_import::CandidateFile candidate;
    candidate.Data = encoded;
    if (candidate.Path.Set(View(relativeBytes)) == false)
    {
        return failed(CS::Limit, QStringLiteral("Cannot prepare candidate catalog within content limits."));
    }
    outcome = replacement.Publish({&candidate, 1}, 0, callbacks);
    if (outcome.Result != CS::Ok)
    {
        return ConvertOutcome(outcome);
    }
    return {CS::Ok, QStringLiteral("Imported source; stable ID retained: ") + id, relative};
}
} // namespace ludus::editor
