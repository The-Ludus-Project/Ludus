#include "import_project.h"
#include "wav_fixture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/audio/source_import/source_replacement.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::audio::source_import;
using namespace import_fixture;
namespace content = ludus::content;
using ContentStatus = content::Status;
constexpr std::string_view CUE_PATH = "sources/midi/first/mix.wav";
constexpr uint32 RATE = 48000;
constexpr uint32 LONG_FRAMES = 4800;
constexpr uint32 SHORT_FRAMES = 1200;

ImportOutcome Import(const Project& project,
                     std::string_view path,
                     std::span<const uint8> wav,
                     const ImportCallbacks& callbacks = {},
                     SourceOrigin origin = SourceOrigin::Midi)
{
    SourceReplacement replacement;
    ImportOutcome outcome = replacement.Begin(project.GetRoot(), CUE, origin);
    ludus::audio::SourceInfo info;
    REQUIRE(ludus::audio::InspectSource(wav, ludus::audio::SourceFormat::Wav, info) == ludus::audio::Status::Ok);
    if (outcome.Result == ContentStatus::Ok)
    {
        outcome = replacement.Validate(info, callbacks);
    }
    if (outcome.Result == ContentStatus::Ok)
    {
        CandidateFile file;
        REQUIRE(file.Path.Set(path) == true);
        file.Data = wav;
        outcome = replacement.Publish({&file, 1}, 0, callbacks);
    }
    return outcome;
}
} // namespace

TEST_CASE("Source replacement adds a row, keeps old revisions and protects row provenance", "[audio][import]")
{
    const Project project;
    const Array<uint8> first = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES);
    const Array<uint8> second = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES, 220.0);
    REQUIRE(Import(project, CUE_PATH, first).Result == ContentStatus::Ok);
    REQUIRE(Import(project, "sources/midi/second/mix.wav", second).Result == ContentStatus::Ok);
    CHECK(project.GetDigest(CUE_PATH) == content::Hash(first));

    // Publishing an already staged revision reuses its identical bytes.
    REQUIRE(Import(project, CUE_PATH, first).Result == ContentStatus::Ok);
    const content::Digest catalog = project.GetDigest("catalog.json");

    const ImportOutcome file = Import(project, "sources/plain.wav", first, {}, SourceOrigin::File);
    CHECK(file.Result == ContentStatus::Conflict);
    CHECK(Contains(file.Message, "saved MIDI recipe") == true);
    CHECK(project.GetDigest("catalog.json") == catalog);

    project.AddRow(CUE, "sources/plain.wav", content::Kind::AudioSource);
    const ImportOutcome midi = Import(project, CUE_PATH, first);
    CHECK(midi.Result == ContentStatus::Conflict);
    CHECK(Contains(midi.Message, "new ID") == true);
    project.AddRow(CUE, "sources/plain.wav", content::Kind::Mesh);
    CHECK(Import(project, CUE_PATH, first).Result == ContentStatus::Conflict);
}

TEST_CASE("Source replacement rejects unusable targets before reading definitions", "[audio][import]")
{
    const Project project;
    SourceReplacement replacement;
    CHECK(replacement.Begin(project.GetRoot(), "Not An ID", SourceOrigin::Midi).Result == ContentStatus::Invalid);
    ImportMessage missing;
    missing.Append(project.GetRoot()).Append("/missing");
    const ImportOutcome absent = replacement.Begin(missing.GetView(), CUE, SourceOrigin::Midi);
    CHECK(absent.Result == ContentStatus::NotFound);
    CHECK(Contains(absent.Message, missing.GetView()) == true);
    const content::Digest stale = content::Hash({});
    CHECK(replacement.Begin(project.GetRoot(), CUE, SourceOrigin::Midi, &stale).Result == ContentStatus::Conflict);
    const StaticArray<uint8, 1> damaged{{'{'}};
    project.Write("catalog.json", damaged);
    CHECK(replacement.Begin(project.GetRoot(), CUE, SourceOrigin::Midi).Result == ContentStatus::Invalid);
    CHECK(project.GetDigest("catalog.json") == content::Hash(damaged));
}

TEST_CASE("A shorter replacement cannot invalidate a saved loop", "[audio][import]")
{
    const Project project;
    const Array<uint8> active = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES);
    const Array<uint8> candidate = ludus::audio::test::MakeSineWav(RATE, 2, SHORT_FRAMES);
    REQUIRE(Import(project, CUE_PATH, active).Result == ContentStatus::Ok);
    project.AddLoopingMusic(LONG_FRAMES);
    const content::Digest catalog = project.GetDigest("catalog.json");
    const content::Digest music = project.GetDigest("theme.json");

    const ImportOutcome rejected = Import(project, "sources/midi/short/mix.wav", candidate);
    CHECK(rejected.Result == ContentStatus::Invalid);
    CHECK(rejected.Stage == ImportStage::Validating);
    CHECK(Contains(rejected.Message, "1200 frames at 48000 Hz") == true);
    CHECK(Contains(rejected.Message, "music/theme ends at frame 4800") == true);
    CHECK(Contains(rejected.Guidance, "at least 4800 frames") == true);
    CHECK(project.GetDigest("catalog.json") == catalog);
    CHECK(project.HasFile("sources/midi/short/mix.wav") == false);

    // Editing the definition is the other repair. The importer never rewrites it.
    project.AddLoopingMusic(SHORT_FRAMES);
    const content::Digest repaired = project.GetDigest("theme.json");
    CHECK((repaired == music) == false);
    CHECK(Import(project, "sources/midi/short/mix.wav", candidate).Result == ContentStatus::Ok);
    CHECK(project.GetDigest("theme.json") == repaired);
}

TEST_CASE("Stale inputs, cancellation and damaged candidates keep the active catalog", "[audio][import]")
{
    const Project project;
    const Array<uint8> active = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES);
    const Array<uint8> next = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES, 220.0);
    constexpr std::string_view NEXT_PATH = "sources/midi/next/mix.wav";
    REQUIRE(Import(project, CUE_PATH, active).Result == ContentStatus::Ok);
    project.AddLoopingMusic(SHORT_FRAMES);
    content::Digest catalog = project.GetDigest("catalog.json");
    struct Context final
    {
        const Project& Owner;
        bool ShouldCancel = false;
    } context{ .Owner = project };
    ImportCallbacks callbacks;
    callbacks.ContextOrNull = &context;
    ContentStatus expected = ContentStatus::Conflict;

    SECTION("a captured input changed")
    {
        callbacks.RecheckInputsOrNull = [](void*) noexcept {
            ImportOutcome outcome;
            outcome.Result = ContentStatus::Conflict;
            return outcome;
        };
    }
    SECTION("a definition changed after validation")
    {
        callbacks.RecheckInputsOrNull = [](void* inputOrNull) noexcept {
            static_cast<Context*>(inputOrNull)->Owner.AddLoopingMusic(LONG_FRAMES);
            return ImportOutcome{};
        };
    }
    SECTION("cancelled while validating")
    {
        callbacks.IsCancelledOrNull = [](void*) noexcept { return true; };
        expected = ContentStatus::Cancelled;
    }
    SECTION("cancellation wins the publication race")
    {
        callbacks.TryBeginPublicationOrNull = [](void*) noexcept { return false; };
        expected = ContentStatus::Cancelled;
    }
    const ImportOutcome outcome = Import(project, NEXT_PATH, next, callbacks);
    CHECK(outcome.Result == expected);
    CHECK(project.GetDigest("catalog.json") == catalog);
    CHECK(project.HasFile(NEXT_PATH) == false);
    CHECK(Import(project, NEXT_PATH, next).Result == ContentStatus::Ok);
}

TEST_CASE("A catalog edited during staging keeps both the edit and the staged candidate", "[audio][import]")
{
    const Project project;
    const Array<uint8> active = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES);
    const Array<uint8> next = ludus::audio::test::MakeSineWav(RATE, 2, LONG_FRAMES, 220.0);
    constexpr std::string_view NEXT_PATH = "sources/midi/next/mix.wav";
    REQUIRE(Import(project, CUE_PATH, active).Result == ContentStatus::Ok);
    ImportCallbacks callbacks;
    callbacks.ContextOrNull = const_cast<Project*>(&project);
    callbacks.TryBeginPublicationOrNull = [](void* inputOrNull) noexcept {
        static_cast<const Project*>(inputOrNull)->AddRow("source/other", "other.wav", content::Kind::AudioSource);
        return true;
    };
    const ImportOutcome outcome = Import(project, NEXT_PATH, next, callbacks);
    CHECK(outcome.Result == ContentStatus::Conflict);
    CHECK(outcome.Candidate.View() == NEXT_PATH);
    CHECK(project.HasFile(NEXT_PATH) == true);

    // The name promises other bytes, so the damaged candidate is never adopted.
    project.Write(NEXT_PATH, active);
    const ImportOutcome damaged = Import(project, NEXT_PATH, next);
    CHECK(damaged.Result == ContentStatus::Conflict);
    CHECK(Contains(damaged.Message, "Restore it from source control") == true);
    project.Write(NEXT_PATH, next);

    // SaveFile's temporary from a killed process is reported with its repair.
    project.Write("catalog.json.ludus-save", active);
    const ImportOutcome interrupted = Import(project, NEXT_PATH, next);
    CHECK(interrupted.Result != ContentStatus::Ok);
    CHECK(Contains(interrupted.Message, "Delete it when no other tool is saving") == true);
}
