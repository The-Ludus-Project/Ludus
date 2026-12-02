#include <ludus/localization/content/localized_content.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/unicode/unicode.hpp>

#include <ludus/audio/audio_system.h>
#include <ludus/content/limits.h>

#include <span>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::localization;
namespace audio = ludus::audio;
namespace content = ludus::content;
namespace foundation = ludus::foundation;
namespace unicode = ludus::foundation::unicode;

namespace
{
constexpr std::string_view PACKAGE = LUDUS_L5_FIXTURE_PACKAGE;
constexpr std::string_view FRENCH_NORTH = "Après \u2068la gare\u2069, dirigez-vous vers le nord.";
constexpr std::string_view STATION_DOMAIN = "fixture/station";
constexpr std::string_view DOMAINS[] = {STATION_DOMAIN};
constexpr uint64 RELEASE_REVISION = 1;
constexpr usize LANGUAGE_BUDGET = usize{1024} * 1024;
constexpr uint32 VOICE_RATE = 48000;
constexpr uint32 PLAYBACK_CHUNK_FRAMES = 2400;
constexpr uint32 CUE_FRAME = 800;
constexpr uint32 EXPECTED_RECORDING_REVISION = 7;
constexpr uint64 INITIAL_PREFERENCE = 1;
constexpr uint64 ENGLISH_PREFERENCE = 2;
constexpr ArgumentDescriptor WAYPOINT_SCHEMA[] = {
    {
        .Name = "waypoint",
        .Type = ArgumentType::Text,
        .Origin = TextOrigin::Game,
        .MaxBytes = 4096,
        .Values = {},
    },
};
constexpr ArgumentValue WAYPOINT[] = {MakeTextArgument("waypoint", "la gare")};
constexpr VisibleMessage NORTH{{{STATION_DOMAIN, "dialogue/north"}, WAYPOINT_SCHEMA}, WAYPOINT};
constexpr VisibleMessage SIGNAL{{{STATION_DOMAIN, "dialogue/signal"}, {}}, {}};
constexpr VisibleMessage OPEN_ACTION{{{STATION_DOMAIN, "menu/open-action"}, {}}, {}};
constexpr VisibleMessage OPEN_STATE{{{STATION_DOMAIN, "menu/open-state"}, {}}, {}};

struct UnicodeLifetime final
{
    ~UnicodeLifetime() noexcept
    {
        static_cast<void>(unicode::ShutdownUnicodeHost());
    }
};

void PublishCatalog(LocalizationContext& inoutContext,
                    std::string_view locale,
                    std::string_view catalog,
                    uint64 preferenceRevision)
{
    LocaleRequest request;
    REQUIRE(inoutContext.RequestLocaleChange({locale, DOMAINS, RELEASE_REVISION, preferenceRevision}, request) ==
            Status::Ok);
    content::Bytes bytes;
    REQUIRE(content::ReadFile(PACKAGE, catalog, kMaxCatalogBytes, bytes) == content::Status::Ok);
    REQUIRE(inoutContext.SubmitCatalog(request,
                                       RELEASE_REVISION,
                                       STATION_DOMAIN,
                                       foundation::MakeBorrowedView(bytes.Data())) == Status::Ok);
    LocalizationSnapshot candidate;
    REQUIRE(inoutContext.PrepareCandidateView(request, 1, {}, candidate) == Status::Ok);
    REQUIRE(inoutContext.CommitLocaleChange(request, candidate, {1, preferenceRevision}) == Status::Ok);
}

LocalizedContent OpenPackage()
{
    LocalizedContent cooked;
    content::Bytes index;
    REQUIRE(content::ReadFile(PACKAGE, "localized-content.json", content::MAX_DOCUMENT_BYTES, index) ==
            content::Status::Ok);
    REQUIRE(cooked.Open(PACKAGE, content::Hash(index.Data()), RELEASE_REVISION) == content::Status::Ok);
    REQUIRE(cooked.Open(PACKAGE, {}, RELEASE_REVISION) == content::Status::Conflict);
    return cooked;
}

std::string_view GetSubtitle(const DialoguePlayback& playback, uint64 frame)
{
    ResolvedText result;
    REQUIRE(playback.GetSubtitle(frame, result) == Status::Ok);
    return result.Text;
}

void RenderChunk(audio::AudioSystem& inoutAudio)
{
    foundation::StaticArray<foundation::float32, PLAYBACK_CHUNK_FRAMES * 2> output{};
    std::span<foundation::float32> samples(output.GetData(), output.GetSize());
    REQUIRE(inoutAudio.RenderOffline(samples,
                                     audio::ChannelLayout::Stereo,
                                     audio::BufferLayout::Interleaved,
                                     PLAYBACK_CHUNK_FRAMES) == audio::Status::Ok);
    bool hasSignal = false;
    for (const foundation::float32 sample : samples)
    {
        hasSignal = hasSignal == true || sample != 0.0F;
    }
    REQUIRE(hasSignal == true);
}

audio::VoiceHandle PlayPinnedVoice(audio::AudioSystem& inoutAudio, const DialoguePlayback& playback)
{
    audio::ClipHandle clip{};
    const foundation::BorrowedView<const uint8> encoded = playback.GetVoiceBytes();
    REQUIRE(inoutAudio.PrepareClip(foundation::MakeSpan(encoded), {}, clip) == audio::Status::Ok);
    audio::PlayParams parameters;
    parameters.Clip = clip;
    audio::VoiceHandle voice{};
    REQUIRE(inoutAudio.PlayClip(parameters, voice) == audio::Status::Ok);
    return voice;
}
} // namespace

TEST_CASE("Cooked dialogue keeps English voice and French subtitles pinned during locale change",
          "[localization][dialogue]")
{
    const bool isVoiceEnabled = GENERATE(true, false);
    REQUIRE(unicode::InitializeUnicodeHost(foundation::GetSystemAllocationDomain()) == unicode::UnicodeStatus::Ok);
    const UnicodeLifetime unicodeLifetime;
    const LocalizedContent cooked = OpenPackage();
    LocalizationContext subtitles(LANGUAGE_BUDGET, foundation::GetSystemAllocationDomain());
    PublishCatalog(subtitles, "fr-FR", "packages/fixture/station/fr-FR.loc", INITIAL_PREFERENCE);
    DialoguePlayback playback;
    const DialogueLineSelection firstLine =
    {
        .Line = "lines/north",
        .VoiceLocale = "en-US",
        .IsVoiceEnabled = isVoiceEnabled,
        .ViewRevision = 1,
    };
    const DialogueLineSelection nextLine =
    {
        .Line = "lines/signal",
        .VoiceLocale = "en-US",
        .IsVoiceEnabled = isVoiceEnabled,
        .ViewRevision = 2,
    };
    REQUIRE(playback.BeginLine(cooked, PACKAGE, firstLine, subtitles, NORTH) == content::Status::Ok);
    const DialogueLineInfo first = playback.GetLine();
    REQUIRE(first.Line == "lines/north");
    REQUIRE(first.Speaker == "mara");
    REQUIRE(first.SubtitleLocale == "fr-FR");
    REQUIRE(first.SubtitleSourceRevision == 2);
    REQUIRE(first.SubtitleRevision == 1);
    REQUIRE(first.HasTimedCues == false);
    REQUIRE(GetSubtitle(playback, 0) == FRENCH_NORTH);
    if (isVoiceEnabled == true)
    {
        REQUIRE(first.Voice.ProviderLocale == "en-US");
        REQUIRE(first.Voice.Revision == EXPECTED_RECORDING_REVISION);
        audio::AudioSystem audioSystem;
        audio::SystemConfig configuration;
        configuration.SystemMode = audio::Mode::Offline;
        configuration.SampleRate = VOICE_RATE;
        REQUIRE(audioSystem.Initialize(configuration) == audio::Status::Ok);
        const audio::VoiceHandle voice = PlayPinnedVoice(audioSystem, playback);
        RenderChunk(audioSystem);
        PublishCatalog(subtitles, "en-US", "packages/fixture/station/en-US.loc", ENGLISH_PREFERENCE);
        REQUIRE(playback.BeginLine(cooked, PACKAGE, nextLine, subtitles, SIGNAL) == content::Status::Conflict);
        REQUIRE(playback.GetLine().Voice.Revision == first.Voice.Revision);
        REQUIRE(playback.GetLine().SubtitleRevision == first.SubtitleRevision);
        REQUIRE(playback.GetLine().SubtitleLocale == "fr-FR");
        REQUIRE(GetSubtitle(playback, PLAYBACK_CHUNK_FRAMES) == FRENCH_NORTH);
        RenderChunk(audioSystem);
        audio::VoiceInfo info{};
        REQUIRE(audioSystem.GetVoiceInfo(voice, info) == audio::Status::Ok);
    }
    else
    {
        REQUIRE(playback.GetVoiceBytes().IsEmpty() == true);
        REQUIRE(first.Voice.Revision == 0);
        PublishCatalog(subtitles, "en-US", "packages/fixture/station/en-US.loc", ENGLISH_PREFERENCE);
        REQUIRE(playback.GetLine().Speaker == "mara");
        REQUIRE(GetSubtitle(playback, PLAYBACK_CHUNK_FRAMES) == FRENCH_NORTH);
    }
    playback.EndLine();
    REQUIRE(playback.BeginLine(cooked, PACKAGE, nextLine, subtitles, SIGNAL) == content::Status::Ok);
    REQUIRE(playback.GetLine().Speaker == "ivo");
    REQUIRE(playback.GetLine().SubtitleLocale == "en-US");
    REQUIRE(playback.GetLine().HasTimedCues == isVoiceEnabled);
    REQUIRE(GetSubtitle(playback, 0) == "Pull the blue lever.");
    REQUIRE(GetSubtitle(playback, CUE_FRAME) == (isVoiceEnabled == true ? "Blue lever." : "Pull the blue lever."));
}

TEST_CASE("A revealed cooked UI state resolves its own stable key after control reordering", "[localization][dialogue]")
{
    LocalizationContext context(LANGUAGE_BUDGET, foundation::GetSystemAllocationDomain());
    PublishCatalog(context, "fr-FR", "packages/fixture/station/fr-FR.loc", INITIAL_PREFERENCE);
    const VisibleMessage initial[] = {OPEN_ACTION};
    const VisibleMessage revealed[] = {OPEN_ACTION, OPEN_STATE};
    const VisibleMessage reordered[] = {OPEN_STATE, OPEN_ACTION};
    LocalizationSnapshot visible;
    ResolvedText text;
    REQUIRE(context.PrepareActiveView(1, initial, visible) == Status::Ok);
    REQUIRE(visible.GetMessageCount() == 1);
    REQUIRE(visible.GetText(0, text) == Status::Ok);
    REQUIRE(text.Text == "Ouvrir");
    REQUIRE(context.PrepareActiveView(2, revealed, visible) == Status::Ok);
    REQUIRE(visible.GetText(1, text) == Status::Ok);
    REQUIRE(text.Text == "Ouverte");
    REQUIRE(context.PrepareActiveView(3, reordered, visible) == Status::Ok);
    REQUIRE(visible.GetText(0, text) == Status::Ok);
    REQUIRE(text.Text == "Ouverte");
    REQUIRE(visible.GetText(1, text) == Status::Ok);
    REQUIRE(text.Text == "Ouvrir");
}
