#include "internal/audio_preview.h"
#include "internal/content_import.h"
#include "internal/score_audition.h"
#include <ludus/audio/audio_source.h>
#include <ludus/audio/content/loader.h>
#include <ludus/foundation/base/assert.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/worker_queue.hpp>

#include <QByteArray>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

#include <atomic>
#include <new>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr uint32 OFFLINE_UPDATES_PER_SECOND = 60;
constexpr uint32 OFFLINE_FRAMES = audio::DEFAULT_SAMPLE_RATE / OFFLINE_UPDATES_PER_SECOND;
constexpr audio::ChannelLayout OFFLINE_LAYOUT = audio::ChannelLayout::Stereo;
constexpr usize OFFLINE_SAMPLES = static_cast<usize>(OFFLINE_FRAMES) * audio::ChannelCount(OFFLINE_LAYOUT);
/// Bound retries when even the two steady sections cannot share the stream pool.
constexpr uint64 HANDOFF_WAIT_TICKS = uint64{10} * OFFLINE_UPDATES_PER_SECOND;
constexpr uint64 TRANSPORT_INTERVAL_TICKS = 6;
constexpr uint32 PREVIEW_POLL_INTERVAL_MICROSECONDS = 16667;
} // namespace
struct AudioPreview::Impl final
{
    explicit Impl(AudioPreview* preview) : Preview(preview) {}
    AudioPreview* Preview;
    threading::WorkerQueue Worker;
    bool HasStarted = false;
    std::atomic<uint64> Epoch{0};
    std::atomic<bool> Closing{false};
    std::atomic<bool> Done{true};
    QMutex Mutex;
    bool HasCommand = false;
    bool StopCommand = false;
    bool MusicCommand = false;
    bool ImportCommand = false;
    ScoreRequest Request;
    ScoreControl Control;
    bool HasControl = false;
    QString File;
    QString Id;
    QString Root;
    audio::content::Sound Sound;
    audio::content::Music Music;
    void ImportSource(const ContentImportSource& source, uint64 epoch)
    {
        struct Context final
        {
            Impl* Owner;
            uint64 Epoch;
        } context{this, epoch};
        ContentImportGate gate;
        ContentImportHooks hooks;
        hooks.Context = &context;
        hooks.Cancelled = [](void* value) noexcept {
            const auto* input = static_cast<Context*>(value);
            return input->Owner->Closing.load(std::memory_order_acquire) ||
                   input->Owner->Epoch.load(std::memory_order_acquire) != input->Epoch;
        };
        const auto result = ImportAudioSource(source, gate, nullptr, hooks);
        Q_EMIT Preview->Message(result.Message);
        if (result.Status == ludus::content::Status::Ok)
        {
            Q_EMIT Preview->Imported(source.Root);
        }
    }
    void Run() noexcept
    {
        audio::BusConfig buses[std::size(PREVIEW_BUSES)];
        buses[0].ParentIndex = audio::kNoParent;
        buses[1].ParentIndex = 0;
        buses[2].ParentIndex = 0;
        StaticArray<audio::GroupConfig, std::size(PREVIEW_GROUPS)> groups{};
        audio::AudioSystem system;
        audio::SystemConfig config;
        config.SystemMode = audio::Mode::Device;
        config.Buses = buses;
        config.Groups = MakeSpan(groups);
        const auto init = system.Initialize(config);
        bool isOffline = false;
        if (init != audio::Status::Ok)
        {
            config.SystemMode = audio::Mode::Offline;
            isOffline = system.Initialize(config) == audio::Status::Ok;
            Q_EMIT Preview->Message(QStringLiteral("Audio device: ") + QString::fromUtf8(audio::ToString(init)));
        }
        audio::content::Loader loader(system);
        audio::app::EventAdapter adapter(system);
        audio::content::Lease lease{};
        bool hasLease = false, pending = false;
        audio::VoiceHandle voice{};
        UniquePtr<ScoreAudition> playing;
        UniquePtr<ScoreAudition> preparing;
        uint64 preparationEpoch = 0;
        uint64 retryTick = 0;
        uint64 firstCapacityTick = 0;
        uint64 tick = 0;
        while (Closing.load(std::memory_order_acquire) == false)
        {
            bool command = false, stop = false, isMusic = false, import = false;
            QString root, file, importId;
            ScoreRequest request;
            ScoreControl control;
            bool hasControl = false;
            uint64 epoch = 0;
            audio::content::Sound sound;
            audio::content::Music music;
            {
                const QMutexLocker locker(&Mutex);
                command = HasCommand;
                hasControl = HasControl;
                control = Control;
                HasControl = false;
                epoch = Epoch.load(std::memory_order_relaxed);
                if (command)
                {
                    stop = StopCommand;
                    isMusic = MusicCommand;
                    import = ImportCommand;
                    root = Root;
                    file = File;
                    importId = Id;
                    request = Request;
                    sound = Sound;
                    music = Music;
                    HasCommand = false;
                }
            }
            if (command)
            {
                loader.Cancel();
                pending = false;
                preparing.Reset();
                if (stop)
                {
                    playing.Reset();
                    system.StopAll();
                }
                else if (request.Run != 0)
                {
                    preparationEpoch = epoch;
                    retryTick = 0;
                    if (init == audio::Status::Ok || isOffline == true)
                    {
                        preparing.Reset(new (std::nothrow) ScoreAudition(system, request));
                    }
                    if (preparing.Get() == nullptr || preparing->Begin() == false)
                    {
                        preparing.Reset();
                        Q_EMIT Preview->Transport(
                            request.Run,
                            init == audio::Status::Ok || isOffline == true
                                ? QStringLiteral("Cannot prepare this score. Check the ID and catalog, then retry.")
                                : QStringLiteral("No playback device. Connect an output and reopen the project."));
                        Q_EMIT Preview->Rejected(request.Run, playing.Get() != nullptr ? playing->Run() : 0);
                    }
                }
                else if (import)
                {
                    ImportSource({ .Root = root, .File = file, .Id = importId }, epoch);
                }
                else
                {
                    if (init != audio::Status::Ok)
                    {
                        Q_EMIT Preview->Message(QStringLiteral("Preview device unavailable: ") +
                                                QString::fromUtf8(audio::ToString(init)));
                        continue;
                    }
                    const auto encodedRoot = root.toUtf8();
                    const auto id = isMusic ? music.Id.View() : sound.Id.View();
                    // Analysis uses the same decoder on this control worker, never
                    // on the GUI/device thread, and has a separate bounded buffer.
                    ludus::content::Catalog catalog;
                    ludus::content::Bytes bytes;
                    ludus::content::Diagnostic diagnostic;
                    if (ludus::content::ReadFile(encodedRoot.constData(),
                                                 "catalog.json",
                                                 ludus::content::MAX_DOCUMENT_BYTES,
                                                 bytes) == ludus::content::Status::Ok &&
                        catalog.Read(bytes.String(), diagnostic) == ludus::content::Status::Ok)
                    {
                        const auto source =
                            isMusic ? music.Source.View()
                                    : (sound.VariationCount == 0 ? std::string_view{} : sound.Variations[0].View());
                        const auto* entry = catalog.Find(source);
                        if (entry != nullptr && ludus::content::ReadFile(encodedRoot.constData(),
                                                                         entry->Path.View(),
                                                                         audio::BROWSER_ENCODED_CAP_BYTES,
                                                                         bytes) == ludus::content::Status::Ok)
                        {
                            QVector<float32> peaks(512);
                            audio::SourceInfo info;
                            const auto format = entry->Path.View().ends_with(".flac") ? audio::SourceFormat::Flac
                                                                                      : audio::SourceFormat::Wav;
                            if (audio::InspectSource(bytes.Data(),
                                                     format,
                                                     info,
                                                     {peaks.data(), static_cast<usize>(peaks.size())}) ==
                                audio::Status::Ok)
                            {
                                if (Epoch.load(std::memory_order_acquire) == epoch)
                                {
                                    Q_EMIT Preview->Waveform(root, peaks, info.Frames);
                                }
                            }
                        }
                    }
                    if (Epoch.load(std::memory_order_acquire) != epoch)
                    {
                        continue;
                    }
                    const auto result = loader.Begin(encodedRoot.constData(),
                                                     id,
                                                     isMusic ? nullptr : &sound,
                                                     isMusic ? &music : nullptr);
                    pending = result == ludus::content::Status::Pending;
                    Q_EMIT Preview->Message(pending ? QStringLiteral("Preparing draft preview...")
                                                    : QStringLiteral("Draft preparation rejected."));
                }
            }
            if (preparing.Get() != nullptr && tick >= retryTick)
            {
                // A retry already holds the complete score and stinger leases.
                const content::Status status = retryTick == 0 ? preparing->Poll(PREVIEW_ROUTING) : content::Status::Ok;
                if (Closing.load(std::memory_order_acquire) == true ||
                    Epoch.load(std::memory_order_acquire) != preparationEpoch)
                {
                    preparing.Reset();
                }
                else if (status != content::Status::Pending)
                {
                    const audio::Status start =
                        status == content::Status::Ok ? preparing->Start() : audio::Status::InvalidArgument;
                    if (start == audio::Status::Ok)
                    {
                        playing = Move(preparing);
                        if (hasLease == true)
                        {
                            (void)system.Stop(voice);
                            (void)loader.Release(lease);
                            hasLease = false;
                            voice = {};
                        }
                    }
                    else if (start == audio::Status::StreamCapacity && playing.Get() != nullptr &&
                             (retryTick == 0 || tick - firstCapacityTick < HANDOFF_WAIT_TICKS))
                    {
                        // Service and render the old transition below, including its outgoing fade.
                        // Start retires partial preparations, so the candidate can retry intact.
                        if (retryTick == 0)
                        {
                            firstCapacityTick = tick;
                            Q_EMIT Preview->Transport(preparing->Run(),
                                                      QStringLiteral("Waiting for streams. Stop the score to cancel."),
                                                      true);
                        }
                        retryTick = tick + TRANSPORT_INTERVAL_TICKS;
                    }
                    else
                    {
                        Q_EMIT Preview->Transport(
                            preparing->Run(),
                            start == audio::Status::StreamCapacity
                                ? QStringLiteral("No free streams. Stop the current score and retry the audition.")
                                : QStringLiteral(
                                      "Cannot play %1. Check the bus, source IDs, aligned loops and non-looping "
                                      "accents. Stop other streams and retry.")
                                      .arg(preparing->Dependency()));
                        Q_EMIT Preview->Rejected(preparing->Run(), playing.Get() != nullptr ? playing->Run() : 0);
                        preparing.Reset();
                    }
                }
            }
            if (isOffline == true && (playing.Get() != nullptr || preparing.Get() != nullptr))
            {
                StaticArray<float32, OFFLINE_SAMPLES> output{};
                if (system.RenderOffline(MakeSpan(output),
                                         OFFLINE_LAYOUT,
                                         audio::BufferLayout::Interleaved,
                                         OFFLINE_FRAMES) != audio::Status::Ok &&
                    playing.Get() != nullptr)
                {
                    Q_EMIT Preview->Transport(playing->Run(), QStringLiteral("Offline mix failed. Restart the score."));
                    Q_EMIT Preview->Rejected(playing->Run(), 0);
                    playing.Reset();
                }
            }
            if (playing.Get() != nullptr)
            {
                if (hasControl == true && control.Run == playing->Run())
                {
                    const audio::Status result = playing->Control(control);
                    if (result != audio::Status::Ok && result != audio::Status::Pending)
                    {
                        Q_EMIT Preview->Message(
                            QStringLiteral(
                                "Control rejected (%1). Wait for the current cue or restart from a connected section.")
                                .arg(QString::fromUtf8(audio::ToString(result))));
                    }
                }
                const QString report = playing->Update();
                if (tick % TRANSPORT_INTERVAL_TICKS == 0)
                {
                    Q_EMIT Preview->Transport(
                        playing->Run(),
                        isOffline == true ? QStringLiteral("Offline · no output device · ") + report : report);
                }
            }
            if (pending)
            {
                ludus::content::Diagnostic diagnostic;
                audio::content::Lease candidate;
                const content::Status result = loader.Poll(PREVIEW_ROUTING, candidate, diagnostic);
                if (result != ludus::content::Status::Pending)
                {
                    pending = false;
                    if (result == ludus::content::Status::Ok)
                    {
                        audio::content::Music candidateMusic;
                        audio::content::Sound candidateSound;
                        audio::app::EventDescriptor descriptor;
                        const auto previousVoice = voice;
                        audio::Status status = audio::Status::InvalidArgument;
                        if (loader.GetMusic(candidate, candidateMusic) == ludus::content::Status::Ok)
                        {
                            status = loader.PlayMusic(candidate, voice);
                        }
                        else if (loader.GetSound(candidate, candidateSound, descriptor) == ludus::content::Status::Ok)
                        {
                            const auto triggered = adapter.TriggerDescriptor(
                                descriptor,
                                1,
                                (static_cast<uint64>(candidateSound.CooldownMs) * 60 + 999) / 1000,
                                1,
                                tick,
                                candidateSound.SuppressWhileActive);
                            status = triggered.EngineStatus;
                            voice = triggered.Voice;
                        }
                        if (status == audio::Status::Ok)
                        {
                            playing.Reset();
                            if (previousVoice.IsValid())
                            {
                                (void)system.Stop(previousVoice);
                            }
                            if (hasLease)
                            {
                                (void)loader.Release(lease);
                            }
                            lease = candidate;
                            hasLease = true;
                            Q_EMIT Preview->Message(QStringLiteral("Playing draft preview."));
                        }
                        else
                        {
                            (void)loader.Release(candidate);
                            Q_EMIT Preview->Message(QStringLiteral("Preview: ") +
                                                    QString::fromUtf8(audio::ToString(status)));
                        }
                    }
                    else
                    {
                        Q_EMIT Preview->Message(
                            QStringLiteral("Preparation failed; previous valid preview retained. ") +
                            QString::fromUtf8(diagnostic.Field));
                    }
                }
            }
            loader.Service();
            adapter.Update(tick++);
            if (tick % 6 == 0)
            {
                audio::BusMeter meter;
                audio::SystemSnapshot snapshot;
                system.GetSystemSnapshot(snapshot);
                if (system.GetBusMeter(0, meter) == audio::Status::Ok)
                {
                    Q_EMIT Preview->Meter(meter.PostPeakL > meter.PostPeakR ? meter.PostPeakL : meter.PostPeakR,
                                          snapshot.StreamStarvations);
                }
            }
            QThread::usleep(PREVIEW_POLL_INTERVAL_MICROSECONDS);
        }
        preparing.Reset();
        playing.Reset();
        loader.Cancel();
        system.StopAll();
        (void)system.BeginShutdown();
    }
};
AudioPreview::AudioPreview(QObject* parent) : QObject(parent), Impl_(new (std::nothrow) Impl(this)) {}
bool AudioPreview::start()
{
    if (Impl_ == nullptr || Impl_->Closing.load(std::memory_order_acquire) == true)
    {
        return false;
    }
    if (Impl_->HasStarted == true)
    {
        return true;
    }
    Impl_->Done.store(false, std::memory_order_release);
    if (Impl_->Worker.Initialize() != threading::WorkerQueueStatus::Ready)
    {
        Impl_->Done.store(true, std::memory_order_release);
        return false;
    }
    const threading::WorkerQueueStatus submitted = Impl_->Worker.Submit(
        [](void* context) noexcept {
            LUDUS_ASSERT(context != nullptr);
            Impl* implementation = static_cast<Impl*>(context);
            implementation->Run();
            implementation->Done.store(true, std::memory_order_release);
        },
        [](void*) noexcept {},
        Impl_);
    Impl_->HasStarted = submitted == threading::WorkerQueueStatus::Ready;
    if (Impl_->HasStarted == false)
    {
        static_cast<void>(Impl_->Worker.Shutdown());
        Impl_->Done.store(true, std::memory_order_release);
    }
    return Impl_->HasStarted;
}
AudioPreview::~AudioPreview()
{
    Shutdown();
    if (Impl_ != nullptr)
    {
        if (Impl_->HasStarted == true)
        {
            static_cast<void>(Impl_->Worker.Shutdown());
        }
        delete Impl_;
    }
}
void AudioPreview::Play(const QString& root, const audio::content::Sound& sound)
{
    if (start() == false)
    {
        Q_EMIT Message(QStringLiteral("Preview worker unavailable."));
        return;
    }
    const QMutexLocker locker(&Impl_->Mutex);
    Impl_->Request = {};
    Impl_->Root = root;
    Impl_->Sound = sound;
    Impl_->ImportCommand = false;
    Impl_->MusicCommand = false;
    Impl_->StopCommand = false;
    Impl_->Epoch.fetch_add(1, std::memory_order_release);
    Impl_->HasCommand = true;
}
void AudioPreview::Play(const QString& root, const audio::content::Music& music)
{
    if (start() == false)
    {
        Q_EMIT Message(QStringLiteral("Preview worker unavailable."));
        return;
    }
    const QMutexLocker locker(&Impl_->Mutex);
    Impl_->Request = {};
    Impl_->Root = root;
    Impl_->Music = music;
    Impl_->ImportCommand = false;
    Impl_->MusicCommand = true;
    Impl_->StopCommand = false;
    Impl_->Epoch.fetch_add(1, std::memory_order_release);
    Impl_->HasCommand = true;
}
void AudioPreview::Audition(const ScoreRequest& request)
{
    if (start() == false)
    {
        Q_EMIT Transport(request.Run, QStringLiteral("Preview worker unavailable. Reopen the project and retry."));
        Q_EMIT Rejected(request.Run, 0);
        return;
    }
    const QMutexLocker locker(&Impl_->Mutex);
    Impl_->Request = request;
    Impl_->ImportCommand = false;
    Impl_->StopCommand = false;
    Impl_->HasControl = false;
    Impl_->Epoch.fetch_add(1, std::memory_order_release);
    Impl_->HasCommand = true;
}
void AudioPreview::Control(const ScoreControl& control)
{
    if (Impl_ != nullptr)
    {
        const QMutexLocker locker(&Impl_->Mutex);
        if (Impl_->HasControl == true && (Impl_->Control.Operation != ScoreControl::Action::Intensity ||
                                          control.Operation != ScoreControl::Action::Intensity))
        {
            Q_EMIT Message(QStringLiteral("Another control is pending. Retry on the next beat."));
            return;
        }
        Impl_->Control = control;
        Impl_->HasControl = true;
    }
}
void AudioPreview::Import(const ContentImportSource& source)
{
    if (start() == false)
    {
        return;
    }
    const QMutexLocker locker(&Impl_->Mutex);
    Impl_->Request = {};
    Impl_->Root = source.Root;
    Impl_->File = source.File;
    Impl_->Id = source.Id;
    Impl_->ImportCommand = true;
    Impl_->StopCommand = false;
    Impl_->Epoch.fetch_add(1, std::memory_order_release);
    Impl_->HasCommand = true;
}
void AudioPreview::Stop()
{
    if (Impl_ != nullptr)
    {
        const QMutexLocker locker(&Impl_->Mutex);
        Impl_->ImportCommand = false;
        Impl_->StopCommand = true;
        Impl_->Epoch.fetch_add(1, std::memory_order_release);
        Impl_->HasCommand = true;
    }
}
void AudioPreview::Shutdown()
{
    if (Impl_ != nullptr)
    {
        Impl_->Closing.store(true, std::memory_order_release);
    }
}
bool AudioPreview::Finished() const noexcept
{
    return Impl_ == nullptr || Impl_->Done.load(std::memory_order_acquire);
}
} // namespace ludus::editor

bool ludus::editor::AudioPreview::Reset()
{
    if (Finished() == false)
    {
        return false;
    }
    if (Impl_ != nullptr && Impl_->HasStarted == true)
    {
        static_cast<void>(Impl_->Worker.Shutdown());
    }
    delete Impl_;
    Impl_ = new (std::nothrow) Impl(this);
    return Impl_ != nullptr;
}
