#include "play_runtime.hpp"

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <new>

namespace ludus::mobile
{
namespace
{
using foundation::usize;
using foundation::threading::JobGraph;
using foundation::threading::JobHandle;
using foundation::threading::JobOutcome;
using foundation::threading::JobStatus;
using foundation::threading::JobSystem;
constexpr usize CAPTION_COUNT = static_cast<usize>(Caption::Count);
constexpr foundation::StaticArray<std::string_view, CAPTION_COUNT> KEYS{"move",
                                                                        "collect",
                                                                        "save",
                                                                        "saved",
                                                                        "retry",
                                                                        "preserved"};

struct CatalogJob final
{
    PlayResource Resource;
    localization::Catalog Catalog;
    foundation::StaticArray<localization::MessageBinding, CAPTION_COUNT> Bindings{};
};

JobOutcome PrepareCaptions(void* context) noexcept
{
    LUDUS_ASSERT(context != nullptr);
    CatalogJob& job = *static_cast<CatalogJob*>(context);
    localization::Diagnostic diagnostic{};
    if (localization::PrepareCatalog(foundation::MakeSpan(job.Resource.Bytes).first(job.Resource.Size),
                                     foundation::GetSystemAllocationDomain(),
                                     job.Catalog,
                                     diagnostic) != localization::Status::Ok)
    {
        return JobOutcome::Failed;
    }
    for (usize index = 0; index < CAPTION_COUNT; ++index)
    {
        const localization::MessageKey key{"mobile", KEYS[index]};
        localization::ResolvedText text{};
        if (job.Catalog.BindMessage(key, job.Bindings[index]) != localization::Status::Ok ||
            job.Catalog.ResolveStatic(job.Bindings[index], text) != localization::Status::Ok ||
            text.Text.empty() == true)
        {
            return JobOutcome::Failed;
        }
    }
    return JobOutcome::Succeeded;
}
} // namespace

bool PlayCaptions::Load(const PlayStorage& storage) noexcept
{
    // Do I/O on the cold owner path. Only immutable bytes go to the worker.
    CatalogJob job{};
    if (storage.LoadResource("route.catalog", job.Resource).Succeeded() == false)
    {
        return false;
    }
    JobGraph graph;
    JobSystem system;
    JobHandle handle;
    JobOutcome outcome = JobOutcome::Pending;
    if (graph.Initialize({1, 0}) != JobStatus::Ok || graph.Add(PrepareCaptions, &job, handle) != JobStatus::Ok ||
        graph.Seal() != JobStatus::Ok || system.Initialize({ .WorkerCount = 1 }) != JobStatus::Ok ||
        system.Submit(graph) != JobStatus::Ok || system.Wait(outcome, false) != JobStatus::Ok ||
        outcome != JobOutcome::Succeeded)
    {
        return false;
    }
    mCatalog = foundation::Move(job.Catalog);
    mBindings = job.Bindings;
    return true;
}

std::string_view PlayCaptions::GetText(Caption caption) const noexcept
{
    localization::ResolvedText text{};
    const usize index = static_cast<usize>(caption);
    if (index >= CAPTION_COUNT || mCatalog.ResolveStatic(mBindings[index], text) != localization::Status::Ok)
    {
        return {};
    }
    return text.Text;
}

PlayAudio::PlayAudio(audio::Mode mode) noexcept : mMode(mode) {}

bool PlayAudio::IsReady() const noexcept
{
    return mSystem.Get() != nullptr;
}

audio::Status PlayAudio::Start(const PlayStorage& storage) noexcept
{
    if (IsReady() == true)
    {
        return audio::Status::Ok;
    }
    PlayResource resource;
    if (storage.LoadResource("collect.wav", resource).Succeeded() == false)
    {
        return audio::Status::IoError;
    }
    audio::AudioSystem* systemOrNull = new (std::nothrow) audio::AudioSystem();
    foundation::core::UniquePtr<audio::AudioSystem> candidate(systemOrNull);
    if (candidate.Get() == nullptr)
    {
        return audio::Status::OutOfMemory;
    }
    audio::SystemConfig config{};
    config.SystemMode = mMode;
    config.LogicalVoiceCapacity = 2;
    config.MixedVoiceCapacity = 2;
    config.StreamInstanceCapacity = 1;
    const audio::Status opened = candidate->Initialize(config);
    if (opened != audio::Status::Ok)
    {
        return opened;
    }
    const audio::Status prepared =
        candidate->PrepareClip(foundation::MakeSpan(resource.Bytes).first(resource.Size), {}, mCollect);
    if (prepared == audio::Status::Ok)
    {
        mSystem = foundation::Move(candidate);
    }
    return prepared;
}

void PlayAudio::Stop() noexcept
{
    if (IsReady() == true)
    {
        (void)mSystem->BeginShutdown();
        mSystem.Reset();
        mCollect = {};
    }
}

audio::Status PlayAudio::Service() noexcept
{
    if (IsReady() == false)
    {
        return audio::Status::NotReady;
    }
    mSystem->Service();
    return mMode == audio::Mode::Device ? mSystem->GetDeviceStatus() : audio::Status::Ok;
}

audio::Status PlayAudio::PlayCollect() noexcept
{
    audio::VoiceHandle voice;
    return IsReady() == true ? mSystem->PlayClip({ .Clip = mCollect }, voice) : audio::Status::NotReady;
}
} // namespace ludus::mobile
