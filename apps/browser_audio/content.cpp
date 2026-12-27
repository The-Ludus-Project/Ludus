#include "content.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/audio/audio_app_adapter.h>
#include <ludus/audio/content/definitions.h>
#include <ludus/content/content.h>
#include <ludus/content/limits.h>

#include <string_view>

#include <emscripten/emscripten.h>

namespace browser_audio
{
namespace
{
using namespace ludus::audio;
using ludus::content::Catalog;
using ludus::content::Diagnostic;
using ludus::content::Kind;
using ludus::content::Resource;
using ludus::foundation::StaticArray;

constexpr std::string_view THEME = "music/theme";
constexpr std::string_view IMPACT = "sound/impact";
constexpr StaticArray<std::string_view, BUS_COUNT> BUSES{{"master", "music", "sfx"}};
constexpr StaticArray<std::string_view, GROUP_COUNT> GROUPS{{"default", "gym"}};
constexpr content::Routing ROUTING{{BUSES.GetData(), BUSES.GetSize()}, {GROUPS.GetData(), GROUPS.GetSize()}};

Catalog gCatalog;
Playback gCandidate;
Kind gKind = Kind::Sound;

const Resource* ResolveMusic(std::string_view document, Playback& outPlayback) noexcept
{
    content::Music music;
    Diagnostic diagnostic;
    if (content::ReadMusic(document, music, diagnostic) != content::ContentStatus::Ok || music.Id.View() != THEME ||
        content::ValidateMusic(music, gCatalog, ROUTING, outPlayback.Voice.BusIndex, diagnostic) !=
            content::ContentStatus::Ok)
    {
        return nullptr;
    }
    outPlayback.Voice.Gain = music.Gain;
    outPlayback.Voice.Priority = music.Priority;
    outPlayback.Voice.Looping = music.Region.Enabled;
    outPlayback.Source.SourceLoopBegin = music.Region.Begin;
    outPlayback.Source.SourceLoopEnd = music.Region.End;
    return gCatalog.Find(music.Source.View());
}

const Resource* ResolveEffect(std::string_view document, Playback& outPlayback) noexcept
{
    content::Sound sound;
    Diagnostic diagnostic;
    app::EventDescriptor event;
    if (content::ReadSound(document, sound, diagnostic) != content::ContentStatus::Ok || sound.Id.View() != IMPACT ||
        sound.VariationCount != 1 || sound.Positional == true || sound.CooldownMs != 0 ||
        sound.SuppressWhileActive == true ||
        content::Resolve(sound, gCatalog, ROUTING, event, diagnostic) != content::ContentStatus::Ok)
    {
        return nullptr;
    }
    outPlayback.Voice.BusIndex = event.BusIndex;
    outPlayback.Voice.GroupIndex = event.GroupIndex;
    outPlayback.Voice.Gain = event.DefaultGain;
    outPlayback.Voice.Priority = event.Priority;
    outPlayback.Voice.Rate = event.Rate;
    outPlayback.Voice.Looping = event.Looping;
    outPlayback.Source.SourceLoopBegin = sound.Region.Begin;
    outPlayback.Source.SourceLoopEnd = sound.Region.End;
    return gCatalog.Find(sound.Variations[0].View());
}
} // namespace

const Playback& GetCandidate() noexcept
{
    return gCandidate;
}

extern "C" {
EMSCRIPTEN_KEEPALIVE uint32 GetDocumentLimit() noexcept
{
    return ludus::content::MAX_DOCUMENT_BYTES;
}

EMSCRIPTEN_KEEPALIVE void ClearCandidate() noexcept
{
    gCatalog = Catalog{};
    gCandidate = {};
}

// Returned paths borrow the catalog until the owner clears this request.
EMSCRIPTEN_KEEPALIVE const char* ReadCatalog(const char* bytesOrNull, uint32 size, Slot slot) noexcept
{
    Diagnostic diagnostic;
    if (bytesOrNull == nullptr || slot > Slot::Effect ||
        gCatalog.Read({bytesOrNull, size}, diagnostic) != content::ContentStatus::Ok)
    {
        return nullptr;
    }
    gKind = slot == Slot::Music ? Kind::Music : Kind::Sound;
    const Resource* entryOrNull = gCatalog.Find(gKind == Kind::Music ? THEME : IMPACT);
    return entryOrNull != nullptr && entryOrNull->Type == gKind ? entryOrNull->Path.Data : nullptr;
}

EMSCRIPTEN_KEEPALIVE const char* ReadDefinition(const char* bytesOrNull, uint32 size) noexcept
{
    if (bytesOrNull == nullptr)
    {
        return nullptr;
    }
    Playback candidate;
    const std::string_view document{bytesOrNull, size};
    const Resource* sourceOrNull =
        gKind == Kind::Music ? ResolveMusic(document, candidate) : ResolveEffect(document, candidate);
    if (sourceOrNull == nullptr)
    {
        return nullptr;
    }
    candidate.Source.Format =
        sourceOrNull->Path.View().ends_with(".flac") == true ? SourceFormat::Flac : SourceFormat::Wav;
    gCandidate = candidate;
    return sourceOrNull->Path.Data;
}
}
} // namespace browser_audio
