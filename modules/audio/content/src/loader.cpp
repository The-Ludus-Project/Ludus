#include "internal/score_revision.hpp"
#include <ludus/audio/audio_source.h>
#include <ludus/audio/content/loader.h>
#include <ludus/content/limits.h>
#include <ludus/foundation/base/config.h>

#include <atomic>
#include <new>
#if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
#    include "internal/worker_test_hooks.hpp"
#endif
#if LUDUS_TARGET_OS == LUDUS_OS_LINUX || LUDUS_TARGET_OS == LUDUS_OS_MACOS
#    include <pthread.h>
#endif

namespace ludus::audio::content
{
namespace
{
/// A revision slot whose generation reached this value is retired, so handles never wrap.
constexpr uint32 LAST_REUSABLE_GENERATION = 0xFFFFFFFEU;
// Owner provenance is process-local and never reused, including after destruction.
std::atomic<uint64> NEXT_OWNER{1};
uint64 ReserveOwner() noexcept
{
    auto owner = NEXT_OWNER.load(std::memory_order_relaxed);
    while (owner != 0xFFFFFFFFFFFFFFFFULL)
    {
        if (NEXT_OWNER.compare_exchange_weak(owner, owner + 1, std::memory_order_relaxed))
        {
            return owner;
        }
    }
    return 0;
}
#if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
internal::WorkerTestHooks WORKER_TEST_HOOKS;
#endif
SourceFormat Format(std::string_view path) noexcept
{
    return path.ends_with(".flac") ? SourceFormat::Flac : SourceFormat::Wav;
}
struct Acquisition final
{
    Text<4096> Root;
    ResourceId Id;
    Sound Definition;
    Music MusicDefinition;
    foundation::core::UniquePtr<internal::ScoreRevision> Dynamic;
    bool Draft = false;
    bool MusicDraft = false;
    bool IsMusic = false;
    bool HasSnapshot = false;
    ludus::content::Catalog Catalog;
    Bytes Sources[16];
    ludus::content::Digest Digests[16];
    SourceFormat Formats[16]{};
    internal::FileInput* Input = nullptr;
    ~Acquisition() noexcept
    {
        delete Input;
    }
    PreparedClip Prepared[16];
    uint32 Rate = 0;
    uint32 Session = 0;
    SourceInfo Info[16];
    Diagnostic Error;
    std::atomic<bool> Cancelled{false};
    std::atomic<bool> Done{false};
    ContentStatus Result = ContentStatus::Pending;
#if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
    internal::WorkerTestHooks TestHooks;
#endif
#if LUDUS_TARGET_OS == LUDUS_OS_LINUX || LUDUS_TARGET_OS == LUDUS_OS_MACOS
    pthread_t Thread{};
#endif
    void Run() noexcept
    {
        Bytes bytes;
        if (HasSnapshot == false)
        {
            Result = ludus::content::ReadFile(Root.View(), "catalog.json", ludus::content::MAX_DOCUMENT_BYTES, bytes);
            if (Result != ContentStatus::Ok)
            {
                return;
            }
            Result = Catalog.Read(bytes.String(), Error);
            if (Result != ContentStatus::Ok)
            {
                return;
            }
        }
        const auto* entry = Catalog.Find(Id.View());
        if (entry == nullptr)
        {
            Result = ContentStatus::NotFound;
            return;
        }
        IsMusic = entry->Type == ludus::content::Kind::Music;
        if (entry->Type != ludus::content::Kind::Sound && IsMusic == false)
        {
            Result = ContentStatus::Invalid;
            return;
        }
        if (Dynamic.Get() != nullptr)
        {
            Result = IsMusic == true ? Dynamic->Open(Root.View(), Catalog, Cancelled) : ContentStatus::Invalid;
            return;
        }
        if (Draft == false && MusicDraft == false)
        {
            Result =
                ludus::content::ReadFile(Root.View(), entry->Path.View(), ludus::content::MAX_DOCUMENT_BYTES, bytes);
            if (Result != ContentStatus::Ok)
            {
                return;
            }
            Result = IsMusic ? ReadMusic(bytes.String(), MusicDefinition, Error)
                             : ReadSound(bytes.String(), Definition, Error);
            if (IsMusic == true && Result == ContentStatus::Invalid && IsDynamicMusicDocument(bytes.String()) == true)
            {
                Dynamic.Reset(new (std::nothrow) internal::ScoreRevision());
                if (Dynamic.Get() == nullptr)
                {
                    Result = ContentStatus::OutOfMemory;
                    return;
                }
                Result = ReadMusicScore(bytes.String(), Dynamic->Score, Error);
                if (Result == ContentStatus::Ok)
                {
                    Result = Dynamic->Score.Id.View() == Id.View() ? Dynamic->Open(Root.View(), Catalog, Cancelled)
                                                                   : ContentStatus::Invalid;
                }
                return;
            }
            if (Result != ContentStatus::Ok)
            {
                return;
            }
        }
        if ((IsMusic && MusicDefinition.Id.View() != Id.View()) ||
            (IsMusic == false && Definition.Id.View() != Id.View()) || (Draft && IsMusic) ||
            (MusicDraft && IsMusic == false))
        {
            Result = ContentStatus::Invalid;
            return;
        }
        const auto count = IsMusic ? 1 : Definition.VariationCount;
        uint64 total = 0;
        uint32 firstRate = 0;
        uint64 preparedTotal = 0;
        for (usize i = 0; i < count; ++i)
        {
            if (Cancelled.load(std::memory_order_acquire))
            {
                Result = ContentStatus::Cancelled;
                return;
            }
            const auto key = IsMusic ? MusicDefinition.Source.View() : Definition.Variations[i].View();
            const auto* source = Catalog.Find(key);
            if (source == nullptr || source->Type != ludus::content::Kind::AudioSource)
            {
                Result = ContentStatus::NotFound;
                return;
            }
            Formats[i] = Format(source->Path.View());
            if (IsMusic)
            {
                Input = new (std::nothrow) internal::FileInput();
                if (Input == nullptr)
                {
                    Result = ContentStatus::OutOfMemory;
                    return;
                }
                Result = Input->File.Open(Root.View(), source->Path.View());
                if (Result != ContentStatus::Ok || InspectSource(*Input, Formats[i], Info[i]) != Status::Ok)
                {
                    Result = ContentStatus::Invalid;
                    return;
                }
                const auto& loop = MusicDefinition.Region;
                if (loop.Enabled && loop.End > Info[i].Frames)
                {
                    Result = ContentStatus::Invalid;
                    return;
                }
                continue;
            }
            Result = ludus::content::ReadFile(Root.View(), source->Path.View(), BROWSER_ENCODED_CAP_BYTES, Sources[i]);
            if (Result != ContentStatus::Ok)
            {
                return;
            }
            total += Sources[i].Data().size();
            if (total > BROWSER_ENCODED_CAP_BYTES)
            {
                Result = ContentStatus::Limit;
                return;
            }
            Digests[i] = ludus::content::Hash(Sources[i].Data());
            if (InspectSource(Sources[i].Data(), Formats[i], Info[i]) != Status::Ok)
            {
                Result = ContentStatus::Invalid;
                return;
            }
            const auto& loop = IsMusic ? MusicDefinition.Region : Definition.Region;
            if (loop.Enabled && (loop.End > Info[i].Frames || (i != 0 && firstRate != Info[i].SampleRate)))
            {
                Result = ContentStatus::Invalid;
                return;
            }
            ClipDescriptor clipDescriptor;
            clipDescriptor.Format = Formats[i];
            clipDescriptor.SourceLoopBegin = loop.Begin;
            clipDescriptor.SourceLoopEnd = loop.End;
            const auto frames = Info[i].Frames;
            const auto sourceRate = Info[i].SampleRate;
            if (frames / sourceRate >
                RESIDENT_PCM_CAP_BYTES / (static_cast<uint64>(sizeof(float32)) * Info[i].Channels * Rate))
            {
                Result = ContentStatus::Limit;
                return;
            }
            const auto targetFrames =
                (frames / sourceRate) * Rate + ((frames % sourceRate) * Rate + sourceRate - 1) / sourceRate + 2;
            if (targetFrames >
                (RESIDENT_PCM_CAP_BYTES - preparedTotal) / (static_cast<uint64>(sizeof(float32)) * Info[i].Channels))
            {
                Result = ContentStatus::Limit;
                return;
            }
            const auto decoded = Prepared[i].Decode(Sources[i].Data(), clipDescriptor, Rate);
            if (decoded != Status::Ok)
            {
                Result = decoded == Status::OutOfMemory ? ContentStatus::OutOfMemory : ContentStatus::Invalid;
                return;
            }
            preparedTotal += Prepared[i].Bytes();
            if (preparedTotal > RESIDENT_PCM_CAP_BYTES)
            {
                Result = ContentStatus::Limit;
                return;
            }
            Sources[i] = Bytes{};
            firstRate = Info[i].SampleRate;
        }
        Result = ContentStatus::Ok;
    }
};
} // namespace
struct Loader::Impl final
{
    explicit Impl(AudioSystem& audio) noexcept : Audio(audio) {}
    AudioSystem& Audio;
    uint64 Owner = ReserveOwner();
    Acquisition* Pending = nullptr;
    struct Clip final
    {
        bool InUse = false;
        ludus::content::Digest Digest;
        Loop Region;
        ClipHandle Handle;
        uint32 References = 0;
    };
    struct Revision final
    {
        bool InUse = false;
        uint32 Generation = 0;
        uint32 Session = 0;
        bool IsMusic = false;
        Sound Definition;
        Music MusicDefinition;
        foundation::core::UniquePtr<internal::ScoreRevision> Dynamic;
        app::EventDescriptor Descriptor;
        uint32 Clips[16]{};
        usize Count = 0;
        Bytes Encoded;
        SourceFormat Format = SourceFormat::Wav;
        uint32 MusicBus = 0;
        uint32 MusicChannels = 0;
        internal::FileInput* Input = nullptr;
    };
    Clip Clips[64];
    Revision Revisions[64];
    struct Playing final
    {
        bool InUse = false;
        StreamHandle Stream;
        VoiceHandle Voice;
    };
    Playing Streams[4];
    void ReleasePending() noexcept
    {
        delete Pending;
        Pending = nullptr;
    }
    void Drop(uint32 index) noexcept
    {
        auto& clip = Clips[index];
        if (clip.References != 0)
        {
            --clip.References;
        }
        if (clip.References == 0)
        {
            (void)Audio.RetireClip(clip.Handle);
            clip.InUse = false;
        }
    }
};
Loader::Loader(AudioSystem& audio) noexcept : mImpl(new (std::nothrow) Impl(audio)) {}
Loader::~Loader() noexcept
{
    Cancel();
    if (mImpl != nullptr)
    {
        for (uint32 i = 0; i < 64; ++i)
        {
            if (mImpl->Revisions[i].InUse)
            {
                (void)Release({i, mImpl->Revisions[i].Generation, mImpl->Owner});
            }
        }
        for (auto& stream : mImpl->Streams)
        {
            if (stream.InUse)
            {
                (void)mImpl->Audio.Stop(stream.Voice);
                (void)mImpl->Audio.RetireStream(stream.Stream);
            }
        }
        delete mImpl;
    }
}
ContentStatus Loader::Begin(std::string_view root,
                            std::string_view id,
                            const Sound* draft,
                            const Music* musicDraft,
                            const ludus::content::Catalog* snapshot) noexcept
{
    return begin(root, id, draft, musicDraft, snapshot, {});
}
ContentStatus Loader::BeginScoreDraft(std::string_view root, std::string_view id, std::string_view json) noexcept
{
    if (json.empty() == true || json.size() > ludus::content::MAX_DOCUMENT_BYTES)
    {
        return ContentStatus::Invalid;
    }
    return begin(root, id, nullptr, nullptr, nullptr, json);
}
ContentStatus Loader::begin(std::string_view root,
                            std::string_view id,
                            const Sound* draftOrNull,
                            const Music* musicDraftOrNull,
                            const ludus::content::Catalog* snapshotOrNull,
                            std::string_view scoreDraft) noexcept
{
    if (mImpl == nullptr)
    {
        return ContentStatus::OutOfMemory;
    }
    if (mImpl->Pending != nullptr)
    {
        return ContentStatus::Pending;
    }
    if (ludus::content::ValidId(id) == false || root.size() > ludus::content::MAX_ROOT_BYTES ||
        (draftOrNull != nullptr && musicDraftOrNull != nullptr))
    {
        return ContentStatus::Invalid;
    }
    if (mImpl->Owner == 0)
    {
        return ContentStatus::Limit;
    }
    auto* job = new (std::nothrow) Acquisition();
    if (job == nullptr)
    {
        return ContentStatus::OutOfMemory;
    }
    job->Rate = mImpl->Audio.GetSampleRate();
    if (job->Rate == 0)
    {
        delete job;
        return ContentStatus::Invalid;
    }
    job->Session = mImpl->Audio.GetSession();
    (void)job->Root.Set(root);
    (void)job->Id.Set(id);
    if (snapshotOrNull != nullptr)
    {
        for (const ludus::content::Resource& entry : snapshotOrNull->Entries())
        {
            const auto status = job->Catalog.Put(entry);
            if (status != ContentStatus::Ok)
            {
                delete job;
                return status;
            }
        }
        job->HasSnapshot = true;
    }
    if (scoreDraft.empty() == false)
    {
        job->Dynamic.Reset(new (std::nothrow) internal::ScoreRevision());
        if (job->Dynamic.Get() == nullptr)
        {
            delete job;
            return ContentStatus::OutOfMemory;
        }
        const ContentStatus status = ReadMusicScore(scoreDraft, job->Dynamic->Score, job->Error);
        if (status != ContentStatus::Ok || job->Dynamic->Score.Id.View() != id)
        {
            delete job;
            return status == ContentStatus::Ok ? ContentStatus::Invalid : status;
        }
    }
    Bytes canonical;
    Diagnostic error;
    if (draftOrNull != nullptr)
    {
        const ContentStatus result = WriteSound(*draftOrNull, canonical);
        if (result != ContentStatus::Ok)
        {
            delete job;
            return result;
        }
        if (ReadSound(canonical.String(), job->Definition, error) != ContentStatus::Ok)
        {
            delete job;
            return ContentStatus::Invalid;
        }
        job->Draft = true;
    }
    if (musicDraftOrNull != nullptr)
    {
        const ContentStatus result = WriteMusic(*musicDraftOrNull, canonical);
        if (result != ContentStatus::Ok)
        {
            delete job;
            return result;
        }
        if (ReadMusic(canonical.String(), job->MusicDefinition, error) != ContentStatus::Ok)
        {
            delete job;
            return ContentStatus::Invalid;
        }
        job->MusicDraft = true;
    }
#if LUDUS_TARGET_OS == LUDUS_OS_LINUX || LUDUS_TARGET_OS == LUDUS_OS_MACOS
#    if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
    job->TestHooks = WORKER_TEST_HOOKS;
#    endif
    if (pthread_create(
            &job->Thread,
            nullptr,
            [](void* input) -> void* {
                auto* acquisition = static_cast<Acquisition*>(input);
#    if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
                const auto hooks = acquisition->TestHooks;
                if (hooks.BeforeRun != nullptr)
                {
                    hooks.BeforeRun(hooks.Context);
                }
#    endif
                acquisition->Run();
                // Final access to acquisition: acquire-observing Poll may detach
                // and destroy it before this native thread returns. Never add
                // job access or job-owned cleanup after publication. This is the
                // Stage 1 boundary in docs/architecture/resource-management.md.
                acquisition->Done.store(true, std::memory_order_release);
#    if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
                if (hooks.AfterCompletion != nullptr)
                {
                    hooks.AfterCompletion(hooks.Context);
                }
#    endif
                return nullptr;
            },
            job) != 0)
    {
        delete job;
        return ContentStatus::IoError;
    }
    mImpl->Pending = job;
    return ContentStatus::Pending;
#else
    delete job;
    return ContentStatus::Unsupported;
#endif
}
void Loader::RequestCancel() noexcept
{
    if (mImpl != nullptr && mImpl->Pending != nullptr)
    {
        mImpl->Pending->Cancelled.store(true, std::memory_order_release);
    }
}
void Loader::Cancel() noexcept
{
    if (mImpl == nullptr || mImpl->Pending == nullptr)
    {
        return;
    }
    RequestCancel();
#if LUDUS_TARGET_OS == LUDUS_OS_LINUX || LUDUS_TARGET_OS == LUDUS_OS_MACOS
    pthread_join(mImpl->Pending->Thread, nullptr);
#endif
    mImpl->ReleasePending();
}
ContentStatus Loader::Poll(const Routing& routing, Lease& output, Diagnostic& diagnostic) noexcept
{
    if (mImpl == nullptr)
    {
        return ContentStatus::OutOfMemory;
    }
    auto* job = mImpl->Pending;
    if (job == nullptr)
    {
        return ContentStatus::NotFound;
    }
    if (job->Done.load(std::memory_order_acquire) == false)
    {
        return ContentStatus::Pending;
    }
#if LUDUS_TARGET_OS == LUDUS_OS_LINUX || LUDUS_TARGET_OS == LUDUS_OS_MACOS
    // Detach only completed work. On failure retain ownership for Cancel's join;
    // no candidate installation or lease mutation has happened yet.
    if (pthread_detach(job->Thread) != 0)
    {
        return ContentStatus::IoError;
    }
#endif
    SystemSnapshot audioState;
    mImpl->Audio.GetSystemSnapshot(audioState);
    ContentStatus result = job->Cancelled.load(std::memory_order_acquire) == false &&
                                   job->Session == mImpl->Audio.GetSession() && audioState.State == SystemState::Ready
                               ? job->Result
                               : ContentStatus::Cancelled;
    diagnostic = job->Error;
    uint32 index = 64;
    for (uint32 i = 0; i < 64; ++i)
    {
        if (mImpl->Revisions[i].InUse == false && mImpl->Revisions[i].Generation < LAST_REUSABLE_GENERATION)
        {
            index = i;
            break;
        }
    }
    if (result == ContentStatus::Ok && index == 64)
    {
        result = ContentStatus::Limit;
    }
    if (result != ContentStatus::Ok)
    {
        mImpl->ReleasePending();
        return result;
    }
    auto& revision = mImpl->Revisions[index];
    app::EventDescriptor descriptor{};
    uint32 musicBus = 0;
    if (job->Dynamic.Get() != nullptr)
    {
        while (musicBus < routing.Buses.size() && routing.Buses[musicBus] != job->Dynamic->Score.Bus.View())
        {
            ++musicBus;
        }
        result = musicBus < routing.Buses.size() ? ContentStatus::Ok : ContentStatus::NotFound;
    }
    else
    {
        result = job->IsMusic ? ValidateMusic(job->MusicDefinition, job->Catalog, routing, musicBus, diagnostic)
                              : Resolve(job->Definition, job->Catalog, routing, descriptor, diagnostic);
    }
    if (result != ContentStatus::Ok)
    {
        mImpl->ReleasePending();
        return result;
    }
    revision.Count = 0;
    if (job->IsMusic == false)
    {
        for (usize i = 0; i < job->Definition.VariationCount; ++i)
        {
            uint32 clipIndex = 64;
            const auto& region = job->Definition.Region;
            for (uint32 j = 0; j < 64; ++j)
            {
                const auto& clip = mImpl->Clips[j];
                if (clip.InUse && clip.Digest == job->Digests[i] && clip.Region.Enabled == region.Enabled &&
                    clip.Region.Begin == region.Begin && clip.Region.End == region.End &&
                    clip.Handle.Session == mImpl->Audio.GetSession() && mImpl->Audio.IsClipReady(clip.Handle))
                {
                    clipIndex = j;
                    break;
                }
            }
            if (clipIndex == 64)
            {
                for (uint32 j = 0; j < 64; ++j)
                {
                    if (mImpl->Clips[j].InUse == false)
                    {
                        clipIndex = j;
                        break;
                    }
                }
                if (clipIndex == 64)
                {
                    result = ContentStatus::Limit;
                    break;
                }
                auto& clip = mImpl->Clips[clipIndex];
                const auto status = mImpl->Audio.InstallClip(job->Prepared[i], clip.Handle);
                if (status != Status::Ok)
                {
                    result = status == Status::OutOfMemory ? ContentStatus::OutOfMemory : ContentStatus::Invalid;
                    break;
                }
                clip.InUse = true;
                clip.Digest = job->Digests[i];
                clip.Region = region;
                clip.References = 0;
            }
            auto& clip = mImpl->Clips[clipIndex];
            ++clip.References;
            revision.Clips[revision.Count++] = clipIndex;
            descriptor.Variations[i] = clip.Handle;
        }
        if (result != ContentStatus::Ok)
        {
            for (usize i = 0; i < revision.Count; ++i)
            {
                mImpl->Drop(revision.Clips[i]);
            }
            mImpl->ReleasePending();
            return result;
        }
        descriptor.VariationCount = static_cast<uint32>(revision.Count);
        descriptor.EventId = index + 1;
    }
    revision.InUse = true;
    ++revision.Generation;
    revision.Session = job->Session;
    revision.IsMusic = job->IsMusic;
    revision.Dynamic = std::move(job->Dynamic);
    revision.Definition = job->Definition;
    revision.MusicDefinition = job->MusicDefinition;
    revision.Descriptor = descriptor;
    revision.MusicBus = musicBus;
    if (job->IsMusic)
    {
        revision.Input = job->Input;
        job->Input = nullptr;
        revision.Format = job->Formats[0];
        revision.MusicChannels = job->Info[0].Channels;
    }
    output = {index, revision.Generation, mImpl->Owner};
    mImpl->ReleasePending();
    return ContentStatus::Ok;
}
ContentStatus Loader::GetSound(Lease lease, Sound& definition, app::EventDescriptor& descriptor) const noexcept
{
    if (mImpl == nullptr || lease.Slot >= 64 || lease.Owner != mImpl->Owner)
    {
        return ContentStatus::Invalid;
    }
    const auto& revision = mImpl->Revisions[lease.Slot];
    if (revision.InUse == false || revision.Generation != lease.Generation ||
        revision.Session != mImpl->Audio.GetSession() || revision.IsMusic)
    {
        return ContentStatus::Invalid;
    }
    for (usize i = 0; i < revision.Count; ++i)
    {
        if (mImpl->Audio.IsClipReady(revision.Descriptor.Variations[i]) == false)
        {
            return ContentStatus::Cancelled;
        }
    }
    definition = revision.Definition;
    descriptor = revision.Descriptor;
    return ContentStatus::Ok;
}
ContentStatus Loader::GetMusic(Lease lease, Music& definition) const noexcept
{
    if (mImpl == nullptr || lease.Slot >= 64 || lease.Owner != mImpl->Owner)
    {
        return ContentStatus::Invalid;
    }
    const auto& revision = mImpl->Revisions[lease.Slot];
    if (revision.InUse == false || revision.Generation != lease.Generation ||
        revision.Session != mImpl->Audio.GetSession() || revision.IsMusic == false)
    {
        return ContentStatus::Invalid;
    }
    if (revision.Dynamic.Get() != nullptr)
    {
        return ContentStatus::Unsupported;
    }
    definition = revision.MusicDefinition;
    return ContentStatus::Ok;
}
ContentStatus Loader::GetMusicScore(Lease lease, MusicScore& outScore, uint32& outBus) const noexcept
{
    if (mImpl == nullptr || lease.Slot >= std::size(mImpl->Revisions) || lease.Owner != mImpl->Owner)
    {
        return ContentStatus::Invalid;
    }
    const Impl::Revision& revision = mImpl->Revisions[lease.Slot];
    if (revision.InUse == false || revision.Generation != lease.Generation ||
        revision.Session != mImpl->Audio.GetSession() || revision.Dynamic.Get() == nullptr)
    {
        return ContentStatus::Invalid;
    }
    outScore = revision.Dynamic->Score;
    outBus = revision.MusicBus;
    return ContentStatus::Ok;
}

Status Loader::PrepareMusicLayer(Lease lease, usize sectionIndex, usize layerIndex, StreamHandle& outStream) noexcept
{
    if (mImpl == nullptr || lease.Slot >= std::size(mImpl->Revisions) || lease.Owner != mImpl->Owner)
    {
        return Status::InvalidHandle;
    }
    const Impl::Revision& revision = mImpl->Revisions[lease.Slot];
    if (revision.InUse == false || revision.Generation != lease.Generation ||
        revision.Session != mImpl->Audio.GetSession() || revision.Dynamic.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const internal::ScoreRevision& stored = *revision.Dynamic;
    if (sectionIndex >= stored.Score.SectionCount || layerIndex >= stored.Score.Sections[sectionIndex].LayerCount)
    {
        return Status::InvalidArgument;
    }
    const MusicSection& section = stored.Score.Sections[sectionIndex];
    const internal::ScoreLayer& layer = stored.Layers[sectionIndex][layerIndex];
    StreamInput* readerOrNull = layer.Input.Clone();
    foundation::core::UniquePtr<StreamInput> input(readerOrNull);
    if (input.Get() == nullptr)
    {
        return Status::IoError;
    }
    StreamDescriptor descriptor;
    descriptor.Format = layer.Format;
    descriptor.Looping = true;
    descriptor.SourceLoopBegin = section.LoopBegin;
    descriptor.SourceLoopEnd = section.LoopEnd;
    StreamHandle stream;
    const Status result = mImpl->Audio.PrepareStream(std::move(input), descriptor, stream);
    if (result == Status::Ok)
    {
        outStream = stream;
    }
    return result;
}

Status Loader::PrepareMusicStream(Lease lease, PreparedMusicStream& outStream) noexcept
{
    Music definition;
    if (GetMusic(lease, definition) != ContentStatus::Ok)
    {
        return Status::InvalidHandle;
    }
    const Impl::Revision& revision = mImpl->Revisions[lease.Slot];
    StreamDescriptor config{};
    config.Format = revision.Format;
    config.Looping = definition.Region.Enabled;
    config.SourceLoopBegin = definition.Region.Begin;
    config.SourceLoopEnd = definition.Region.End;
    StreamInput* readerOrNull = revision.Input->Clone();
    foundation::core::UniquePtr<StreamInput> input(readerOrNull);
    if (input.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    StreamHandle stream;
    const Status status = mImpl->Audio.PrepareStream(foundation::Move(input), config, stream);
    if (status == Status::Ok)
    {
        outStream.Handle = stream;
        outStream.Bus = revision.MusicBus;
        outStream.Channels = revision.MusicChannels;
    }
    return status;
}

Status Loader::PlayMusic(Lease lease, VoiceHandle& voice) noexcept
{
    Music definition;
    if (GetMusic(lease, definition) != ContentStatus::Ok)
    {
        return Status::InvalidHandle;
    }
    Impl::Playing* freeOrNull = nullptr;
    for (Impl::Playing& playing : mImpl->Streams)
    {
        if (playing.InUse == false)
        {
            freeOrNull = &playing;
            break;
        }
    }
    if (freeOrNull == nullptr)
    {
        return Status::StreamCapacity;
    }
    PreparedMusicStream stream;
    Status status = PrepareMusicStream(lease, stream);
    if (status != Status::Ok)
    {
        return status;
    }
    status = mImpl->Audio.PlayStream(stream.Handle, stream.Bus, definition.Priority, definition.Gain, voice);
    if (status != Status::Ok)
    {
        (void)mImpl->Audio.RetireStream(stream.Handle);
        return status;
    }
    freeOrNull->InUse = true;
    freeOrNull->Stream = stream.Handle;
    freeOrNull->Voice = voice;
    return Status::Ok;
}
ContentStatus Loader::Release(Lease lease) noexcept
{
    if (mImpl == nullptr || lease.Slot >= 64 || lease.Owner != mImpl->Owner)
    {
        return ContentStatus::Invalid;
    }
    auto& revision = mImpl->Revisions[lease.Slot];
    if (revision.InUse == false || revision.Generation != lease.Generation)
    {
        return ContentStatus::Invalid;
    }
    for (usize i = 0; i < revision.Count; ++i)
    {
        mImpl->Drop(revision.Clips[i]);
    }
    revision.Encoded = Bytes{};
    delete revision.Input;
    revision.Input = nullptr;
    revision.Dynamic.Reset();
    revision.InUse = false;
    return ContentStatus::Ok;
}
void Loader::Service() noexcept
{
    if (mImpl == nullptr)
    {
        return;
    }
    mImpl->Audio.Service();
    for (auto& playing : mImpl->Streams)
    {
        if (playing.InUse == false)
        {
            continue;
        }
        VoiceInfo info;
        if (mImpl->Audio.GetVoiceInfo(playing.Voice, info) != Status::Ok || info.State == VoiceState::Terminal)
        {
            (void)mImpl->Audio.RetireStream(playing.Stream);
            playing.InUse = false;
        }
    }
}
#if defined(LUDUS_AUDIO_CONTENT_WORKER_TESTING)
void internal::SetWorkerTestHooks(WorkerTestHooks hooks) noexcept
{
    WORKER_TEST_HOOKS = hooks;
}
#endif
} // namespace ludus::audio::content
