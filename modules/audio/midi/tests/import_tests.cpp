#include "import_project.h"
#include "midi_fixture.h"
#include "wav_fixture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/audio/audio_system.h>
#include <ludus/audio/content/loader.h>
#include <ludus/audio/midi/import.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using namespace import_fixture;
using namespace ludus::audio::midi;
namespace audio = ludus::audio;
using audio::source_import::ImportCallbacks;
using audio::source_import::ImportStage;
constexpr uint64 ARC_FRAMES = 60000;
constexpr uint64 ARC_LOOP_END = 42000;
constexpr uint64 PULSE_LOOP_END = 24000;
constexpr uint32 BANK_RATE = 48000;
constexpr std::string_view BANK_JSON =
    R"({"version":1,"rate":48000,"origin":"Ludus test tone","terms":"MIT","patches":[)"
    R"({"sample":"tones/a.wav","bank":0,"channel":0,"drum":false,"number":41,"root":60,"gain":500,)"
    R"("attack":0,"release":64,"begin":0,"end":0},)"
    R"({"sample":"tones/a.wav","bank":0,"channel":0,"drum":false,"number":0,"root":60,"gain":500,)"
    R"("attack":0,"release":64,"begin":0,"end":0}]})";

std::span<const uint8> ToBytes(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

ImportRequest MakeRequest(const Project& project, std::string_view score = "arc.mid", std::string_view bank = {})
{
    ImportRequest request;
    request.Content = project.GetRoot();
    request.Project = project.GetRoot();
    request.Id = CUE;
    request.Score = score;
    request.Bank = bank;
    return request;
}

void WriteInputs(const Project& project)
{
    project.Write("arc.mid", midi_fixture::ARC);
    project.Write("pulse.mid", midi_fixture::PULSE);
    project.Write("bank.json", ToBytes(BANK_JSON));
    project.Write("tones/a.wav", audio::test::MakeSineWav(BANK_RATE, 1, BANK_RATE));
}

ImportReport Import(const ImportRequest& request, const ImportCallbacks& callbacks = {})
{
    ImportReport report = ImportScore(request, callbacks);
    INFO(report.Outcome.Message.GetView());
    REQUIRE(report.Outcome.Result == ContentStatus::Ok);
    return report;
}

content::ResourcePath JoinPath(std::string_view directory, std::string_view file)
{
    ImportMessage joined;
    joined.Append(directory).Append(file);
    content::ResourcePath result;
    REQUIRE(result.Set(joined.GetView()) == true);
    return result;
}

content::ResourcePath MakePath(const ImportReport& report, std::string_view file)
{
    const std::string_view path = report.Path.View();
    return JoinPath(path.substr(0, path.size() - MIX_FILE.size()), file);
}

Recipe MakeRecipe()
{
    Recipe recipe;
    recipe.IsStarterBank = false;
    recipe.Frames = ARC_FRAMES;
    recipe.Score = content::Hash(ToBytes("score"));
    recipe.Bank = content::Hash(ToBytes("bank"));
    recipe.Wav = content::Hash(ToBytes("wav"));
    for (const std::string_view path : {"a.wav", "tones/b.flac"})
    {
        RecipeSample sample;
        REQUIRE(sample.Path.Set(path) == true);
        sample.Revision = content::Hash(ToBytes(path));
        recipe.Samples.Add(sample);
    }
    return recipe;
}

ContentStatus Acquire(audio::content::Loader& inoutLoader, const Project& project, audio::content::Lease& outLease)
{
    constexpr uint32 MAX_POLLS = 5000;
    constexpr StaticArray<std::string_view, 1> BUSES{{"master"}};
    constexpr StaticArray<std::string_view, 1> GROUPS{{"default"}};
    const audio::content::Routing routing{ .Buses = BUSES, .Groups = GROUPS };
    ContentStatus status = inoutLoader.Begin(project.GetRoot(), "music/theme");
    content::Diagnostic diagnostic;
    for (uint32 i = 0; i < MAX_POLLS && status == ContentStatus::Pending; ++i)
    {
        status = inoutLoader.Poll(routing, outLease, diagnostic);
        threading::SleepFor(time::Milliseconds(1));
    }
    return status;
}

/// Mix the leased cue from its start. Streams may lag the offline clock, so wait for sound first.
float32 MeasurePeak(audio::AudioSystem& inoutSystem, audio::content::Loader& inoutLoader, audio::content::Lease lease)
{
    constexpr usize FRAMES = 512;
    constexpr uint32 BLOCKS = 60;
    constexpr uint32 DRAIN_BLOCKS = 20;
    audio::VoiceHandle voice;
    REQUIRE(inoutLoader.PlayMusic(lease, voice) == audio::Status::Ok);
    float32 peak = 0;
    for (uint32 i = 0; i < BLOCKS + DRAIN_BLOCKS; ++i)
    {
        StaticArray<float32, FRAMES * 2> output{};
        REQUIRE(
            inoutSystem.RenderOffline(output, audio::ChannelLayout::Stereo, audio::BufferLayout::Interleaved, FRAMES) ==
            audio::Status::Ok);
        if (i == BLOCKS)
        {
            // Let the stop fade finish, so the next measurement starts from silence.
            REQUIRE(inoutSystem.Stop(voice) == audio::Status::Ok);
        }
        for (const float32 sample : output)
        {
            const float32 level = sample < 0 ? -sample : sample;
            peak = level > peak ? level : peak;
        }
        inoutLoader.Service();
        threading::SleepFor(time::Milliseconds(1));
    }
    return peak;
}
} // namespace

TEST_CASE("Recipes round trip and every field changes the key", "[midi][recipe]")
{
    const Recipe recipe = MakeRecipe();
    content::Bytes json;
    REQUIRE(WriteRecipe(recipe, json) == ContentStatus::Ok);
    Recipe parsed;
    REQUIRE(ReadRecipe(json.String(), parsed) == ContentStatus::Ok);
    const content::Digest key = ComputeRecipeKey(recipe);
    CHECK(ComputeRecipeKey(parsed) == key);
    content::Bytes again;
    REQUIRE(WriteRecipe(parsed, again) == ContentStatus::Ok);
    CHECK(again.String() == json.String());

    const content::Digest other = content::Hash({});
    using Edit = void (*)(Recipe&, const content::Digest&);
    constexpr StaticArray<Edit, 9> EDITS{{
        [](Recipe& inoutRecipe, const content::Digest&) { ++inoutRecipe.Renderer; },
        [](Recipe& inoutRecipe, const content::Digest&) { --inoutRecipe.Gain; },
        [](Recipe& inoutRecipe, const content::Digest&) { ++inoutRecipe.Frames; },
        [](Recipe& inoutRecipe, const content::Digest& digest) { inoutRecipe.Score = digest; },
        [](Recipe& inoutRecipe, const content::Digest& digest) { inoutRecipe.Bank = digest; },
        [](Recipe& inoutRecipe, const content::Digest& digest) { inoutRecipe.Wav = digest; },
        [](Recipe& inoutRecipe, const content::Digest& digest) { inoutRecipe.Samples[1].Revision = digest; },
        [](Recipe& inoutRecipe, const content::Digest&) { (void)inoutRecipe.Samples[0].Path.Set("b.wav"); },
        [](Recipe& inoutRecipe, const content::Digest&) { inoutRecipe.Samples.RemoveLast(); },
    }};
    for (const Edit edit : EDITS)
    {
        Recipe changed = MakeRecipe();
        edit(changed, other);
        CHECK((ComputeRecipeKey(changed) == key) == false);
    }
}

TEST_CASE("Recipes reject unknown schemas and malformed fields without changing the output", "[midi][recipe]")
{
    content::Bytes json;
    REQUIRE(WriteRecipe(MakeRecipe(), json) == ContentStatus::Ok);
    struct Change final
    {
        std::string_view From;
        std::string_view To;
        ContentStatus Expected;
    };
    constexpr StaticArray<Change, 8> CHANGES{{
        { .From = "\"version\":1", .To = "\"version\":2", .Expected = ContentStatus::Unsupported },
        { .From = "\"overrides\":[]", .To = "\"overrides\":[1]", .Expected = ContentStatus::Unsupported },
        { .From = "\"rate\":48000", .To = "\"rate\":44100", .Expected = ContentStatus::Unsupported },
        { .From = "\"frames\":60000", .To = "\"frames\":0", .Expected = ContentStatus::Invalid },
        { .From = "\"gain\":1000", .To = "\"gain\":1001", .Expected = ContentStatus::Invalid },
        { .From = "\"project\"", .To = "\"starter-v1\"", .Expected = ContentStatus::Invalid },
        { .From = "\"a.wav\"", .To = "\"../a.wav\"", .Expected = ContentStatus::Invalid },
        { .From = "\"a.wav\"", .To = "\"z.wav\"", .Expected = ContentStatus::Invalid },
    }};
    for (const Change& change : CHANGES)
    {
        const std::string_view text = json.String();
        const usize at = text.find(change.From);
        REQUIRE(at != std::string_view::npos);
        ImportMessage edited;
        edited.Append(text.substr(0, at)).Append(change.To).Append(text.substr(at + change.From.size()));
        Recipe output;
        output.Gain = 7;
        INFO(change.To);
        CHECK(ReadRecipe(edited.GetView(), output) == change.Expected);
        CHECK(output.Gain == 7);
    }
    Recipe output;
    CHECK(ReadRecipe("{", output) != ContentStatus::Ok);
}

TEST_CASE("A dry run resolves the recipe without creating a file", "[midi][import]")
{
    const Project project;
    WriteInputs(project);
    ImportRequest request = MakeRequest(project);
    request.IsDryRun = true;
    const ImportReport planned = Import(request);
    CHECK(planned.Settings.Frames == ARC_FRAMES);
    CHECK(project.HasFile("catalog.json") == false);
    CHECK(project.HasFile(planned.Path.View()) == false);
    request.IsDryRun = false;
    const ImportReport published = Import(request);
    CHECK(published.Key == planned.Key);
    CHECK(project.GetDigest(published.Path.View()) == planned.Settings.Wav);
    CHECK(project.GetDigest(MakePath(published, SCORE_FILE).View()) == content::Hash(midi_fixture::ARC));
}

TEST_CASE("An ID rebuilds from its saved bank after the authoring inputs are gone", "[midi][import]")
{
    const Project project;
    WriteInputs(project);
    ImportRequest request = MakeRequest(project, "arc.mid", "bank.json");
    request.HasGain = true;
    request.Gain = 800;
    const ImportReport first = Import(request);
    REQUIRE(first.Settings.Samples.GetSize() == 1);
    CHECK(project.HasFile(MakePath(first, "bank/tones/a.wav").View()) == true);
    CHECK(project.HasFile(MakePath(first, BANK_FILE).View()) == true);
    const content::Digest catalog = project.GetDigest("catalog.json");

    // A second root holds nothing but the content directory's files.
    const Project moved;
    for (const std::string_view file :
         {MIX_FILE, SCORE_FILE, RECIPE_FILE, BANK_FILE, std::string_view("bank/tones/a.wav")})
    {
        content::Bytes bytes;
        const content::ResourcePath path = MakePath(first, file);
        REQUIRE(content::ReadFile(project.GetRoot(), path.View(), content::MAX_SAVE_BYTES, bytes) == ContentStatus::Ok);
        moved.Write(path.View(), bytes.Data());
    }
    moved.AddRow(CUE, first.Path.View(), content::Kind::AudioSource);
    const ImportReport rebuilt = Import(MakeRequest(moved, {}));
    CHECK(rebuilt.IsReproduced == true);
    CHECK(rebuilt.Key == first.Key);
    CHECK(moved.GetDigest("catalog.json") == catalog);

    // A new score keeps the saved bank and gain.
    moved.Write("pulse.mid", midi_fixture::PULSE);
    const ImportReport next = Import(MakeRequest(moved, "pulse.mid"));
    CHECK(next.Settings.Bank == first.Settings.Bank);
    CHECK(next.Settings.Gain == 800);
    CHECK(next.IsReproduced == false);
    CHECK(moved.HasFile(first.Path.View()) == true);

    // Damage is named and never rendered. A complete new request replaces it.
    moved.Write(MakePath(next, "bank/tones/a.wav").View(), audio::test::MakeSineWav(BANK_RATE, 1, BANK_RATE, 220.0));
    const ImportReport damaged = ImportScore(MakeRequest(moved, {}));
    CHECK(damaged.Outcome.Result == ContentStatus::Invalid);
    CHECK(Contains(damaged.Outcome.Message, "incomplete or changed") == true);
    moved.Write(MakePath(next, RECIPE_FILE).View(), ToBytes("{}"));
    CHECK(ImportScore(MakeRequest(moved, "pulse.mid")).Outcome.Result != ContentStatus::Ok);
    ImportRequest complete = MakeRequest(moved, "pulse.mid", STARTER_BANK_NAME);
    complete.HasGain = true;
    CHECK(Import(complete).HasPrevious == false);
}

TEST_CASE("Inputs edited during a render stop publication", "[midi][import]")
{
    const Project project;
    WriteInputs(project);
    struct Edit final
    {
        const Project& Owner;
        std::string_view Path;
    };
    for (const std::string_view path : {"arc.mid", "bank.json", "tones/a.wav"})
    {
        Edit edit{ .Owner = project, .Path = path };
        ImportCallbacks callbacks;
        callbacks.ContextOrNull = &edit;
        callbacks.RecheckInputsOrNull = [](void* inputOrNull) noexcept {
            const Edit& change = *static_cast<const Edit*>(inputOrNull);
            change.Owner.Write(change.Path, ToBytes("edited"));
            return audio::source_import::ImportOutcome{};
        };
        const ImportReport report = ImportScore(MakeRequest(project, "arc.mid", "bank.json"), callbacks);
        CHECK(report.Outcome.Result == ContentStatus::Conflict);
        CHECK(report.Outcome.Stage == ImportStage::Checking);
        CHECK(Contains(report.Outcome.Message, path) == true);
        CHECK(project.HasFile("catalog.json") == false);
        CHECK(project.HasFile(report.Path.View()) == false);
        WriteInputs(project);
    }
    Import(MakeRequest(project, "arc.mid", "bank.json"));
}

TEST_CASE("A recipe from another renderer needs explicit acceptance", "[midi][import]")
{
    const Project project;
    WriteInputs(project);
    const ImportReport current = Import(MakeRequest(project));
    Recipe older = MakeRecipe();
    older.IsStarterBank = true;
    older.Samples.Clear();
    older.Renderer = RENDERER_VERSION + 1;
    older.Score = current.Settings.Score;
    older.Bank = current.Settings.Bank;
    content::Bytes json;
    REQUIRE(WriteRecipe(older, json) == ContentStatus::Ok);
    ImportMessage directory;
    directory.Append("sources/midi/");
    for (const uint8 byte : ComputeRecipeKey(older).Data)
    {
        constexpr std::string_view DIGITS = "0123456789abcdef";
        directory.Append(DIGITS.substr(byte >> 4, 1)).Append(DIGITS.substr(byte & 15, 1));
    }
    directory.Append("/");
    project.Write(JoinPath(directory.GetView(), RECIPE_FILE).View(), json.Data());
    project.Write(JoinPath(directory.GetView(), SCORE_FILE).View(), midi_fixture::ARC);
    project.Write(JoinPath(directory.GetView(), MIX_FILE).View(), audio::test::MakeSineWav(BANK_RATE, 2, BANK_RATE));
    project.AddRow(CUE, JoinPath(directory.GetView(), MIX_FILE).View(), content::Kind::AudioSource);
    const content::Digest catalog = project.GetDigest("catalog.json");

    ImportRequest request = MakeRequest(project, {});
    const ImportReport refused = ImportScore(request);
    CHECK(refused.Outcome.Result == ContentStatus::Conflict);
    CHECK(Contains(refused.Outcome.Message, "different audio") == true);
    CHECK(Contains(refused.Outcome.Message, "--accept-renderer") == true);
    CHECK(project.GetDigest("catalog.json") == catalog);
    request.ShouldAcceptRenderer = true;
    const ImportReport accepted = Import(request);
    CHECK(accepted.Key == current.Key);
    CHECK(accepted.Previous.Renderer == older.Renderer);
}

TEST_CASE("A shorter render respects saved loops and leaves old leases playing", "[midi][import]")
{
    const Project project;
    WriteInputs(project);
    const ImportReport arc = Import(MakeRequest(project));
    project.AddLoopingMusic(ARC_LOOP_END);
    audio::AudioSystem system;
    REQUIRE(system.Initialize({}) == audio::Status::Ok);
    audio::content::Loader loader(system);
    audio::content::Lease before;
    REQUIRE(Acquire(loader, project, before) == ContentStatus::Ok);
    CHECK(MeasurePeak(system, loader, before) > 0.0F);

    const ImportReport rejected = ImportScore(MakeRequest(project, "pulse.mid"));
    CHECK(rejected.Outcome.Result == ContentStatus::Invalid);
    CHECK(rejected.Outcome.Stage == ImportStage::Validating);
    CHECK(rejected.Settings.Frames < ARC_LOOP_END);
    CHECK(rejected.Settings.Frames >= PULSE_LOOP_END);
    CHECK(Contains(rejected.Outcome.Message, "music/theme ends at frame 42000") == true);
    CHECK(Contains(rejected.Outcome.Guidance, "42000") == true);
    CHECK(project.HasFile(rejected.Path.View()) == false);

    project.AddLoopingMusic(PULSE_LOOP_END);
    ImportRequest silent = MakeRequest(project, "pulse.mid");
    silent.HasGain = true;
    silent.Gain = 0;
    const ImportReport pulse = Import(silent);
    CHECK(pulse.Previous.Wav == arc.Settings.Wav);
    audio::content::Lease after;
    REQUIRE(Acquire(loader, project, after) == ContentStatus::Ok);
    // The new revision is silent, so sound can only come from the earlier lease.
    CHECK(MeasurePeak(system, loader, after) == 0.0F);
    CHECK(MeasurePeak(system, loader, before) > 0.0F);
    REQUIRE(loader.Release(after) == ContentStatus::Ok);
    REQUIRE(loader.Release(before) == ContentStatus::Ok);
    REQUIRE(system.BeginShutdown() == audio::Status::Ok);
}
