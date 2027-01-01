// Installed-SDK fixture for import_midi.py. Plays published Music through the
// production loader and mixer, and edits an input at the final import check.
#include <ludus/audio/audio_system.h>
#include <ludus/audio/content/loader.h>
#include <ludus/audio/midi/import.h>
#include <ludus/content/content.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <span>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace audio = ludus::audio;
namespace midi = ludus::audio::midi;
using ContentStatus = ludus::content::Status;
constexpr uint32 CHANNELS = 2;
constexpr uint32 BLOCK_FRAMES = 512;
constexpr time::Duration WORKER_INTERVAL = time::Milliseconds(1);

bool Acquire(audio::content::Loader& inoutLoader,
             std::string_view root,
             std::string_view id,
             audio::content::Lease& outLease) noexcept
{
    constexpr uint32 MAX_POLLS = 10000;
    constexpr StaticArray<std::string_view, 1> BUSES{{"music"}};
    constexpr StaticArray<std::string_view, 1> GROUPS{{"default"}};
    const audio::content::Routing routing{ .Buses = BUSES, .Groups = GROUPS };
    ludus::content::Diagnostic diagnostic;
    ContentStatus status = inoutLoader.Begin(root, id);
    for (uint32 i = 0; i < MAX_POLLS && status == ContentStatus::Pending; ++i)
    {
        status = inoutLoader.Poll(routing, outLease, diagnostic);
        threading::SleepFor(WORKER_INTERVAL);
    }
    return status == ContentStatus::Ok;
}

/// Save interleaved stereo float32 output from the first frame of a Music definition.
bool Play(std::string_view root, std::string_view id, std::string_view output, uint32 frames) noexcept
{
    audio::AudioSystem system;
    if (system.Initialize({}) != audio::Status::Ok)
    {
        return false;
    }
    audio::content::Loader loader(system);
    audio::content::Lease lease;
    audio::VoiceHandle voice;
    Array<float32> samples;
    if (Acquire(loader, root, id, lease) == false || loader.PlayMusic(lease, voice) != audio::Status::Ok ||
        samples.TryResize(usize{frames} * CHANNELS) == false)
    {
        return false;
    }
    for (uint32 position = 0; position < frames;)
    {
        // Let the decode worker refill while rendering faster than real time.
        threading::SleepFor(WORKER_INTERVAL);
        const uint32 count = math::Min(BLOCK_FRAMES, frames - position);
        if (system.RenderOffline(std::span(samples.GetData(), samples.GetSize())
                                     .subspan(usize{position} * CHANNELS, usize{count} * CHANNELS),
                                 audio::ChannelLayout::Stereo,
                                 audio::BufferLayout::Interleaved,
                                 count) != audio::Status::Ok)
        {
            return false;
        }
        position += count;
        loader.Service();
    }
    audio::SystemSnapshot snapshot;
    system.GetSystemSnapshot(snapshot);
    const std::span<const uint8> bytes{reinterpret_cast<const uint8*>(samples.GetData()),
                                       samples.GetSize() * sizeof(float32)};
    return snapshot.StreamStarvations == 0 && loader.Release(lease) == ContentStatus::Ok &&
           system.BeginShutdown() == audio::Status::Ok &&
           ludus::content::SaveFile(".", output, bytes, nullptr) == ContentStatus::Ok;
}

/// Import again while another tool replaces one input. Only a Conflict is correct.
bool RejectStaleInput(std::string_view score, std::string_view bank, std::string_view edited) noexcept
{
    midi::ImportRequest request;
    request.Content = "content";
    request.Project = ".";
    request.Id = "source/arc";
    request.Score = score;
    request.Bank = bank;
    audio::source_import::ImportCallbacks callbacks;
    callbacks.ContextOrNull = &edited;
    callbacks.RecheckInputsOrNull = [](void* inputOrNull) noexcept {
        const std::string_view path = *static_cast<const std::string_view*>(inputOrNull);
        audio::source_import::ImportOutcome outcome;
        ludus::content::Bytes previous;
        outcome.Result = ludus::content::ReadFile(".", path, ludus::content::MAX_SAVE_BYTES, previous);
        if (outcome.Result == ContentStatus::Ok)
        {
            constexpr StaticArray<uint8, 1> EDITED{{0}};
            const ludus::content::Digest digest = ludus::content::Hash(previous.Data());
            outcome.Result = ludus::content::SaveFile(".", path, EDITED, &digest);
        }
        return outcome;
    };
    const midi::ImportReport report = midi::ImportScore(request, callbacks);
    return report.Outcome.Result == ContentStatus::Conflict &&
           report.Outcome.Stage == audio::source_import::ImportStage::Checking;
}
} // namespace

int main(int count, char** arguments)
{
    constexpr int STALE_COUNT = 5;
    constexpr int PLAY_COUNT = 6;
    const std::string_view verb = count > 1 ? arguments[1] : "";
    if (verb == "stale" && count == STALE_COUNT)
    {
        return RejectStaleInput(arguments[2], arguments[3], arguments[STALE_COUNT - 1]) == true ? 0 : 1;
    }
    uint64 frames = 0;
    const std::string_view text = count == PLAY_COUNT ? arguments[PLAY_COUNT - 1] : "";
    constexpr uint64 MAX_PLAY_FRAMES = uint64{audio::DEFAULT_SAMPLE_RATE} * 60;
    if (verb != "play" || ParseUint64(text.data(), text.size(), frames) != NumberParseStatus::Success ||
        frames > MAX_PLAY_FRAMES)
    {
        return 2;
    }
    return Play(arguments[2], arguments[3], arguments[4], static_cast<uint32>(frames)) == true ? 0 : 1;
}
