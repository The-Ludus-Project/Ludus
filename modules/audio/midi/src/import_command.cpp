#include "internal/import_command.h"
#include "internal/recipe.h"

#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/logging/log_format.hpp>

#include <ludus/audio/midi/import.h>

#include <string_view>

namespace ludus::audio::midi::internal
{
namespace
{
using namespace ludus::foundation;
using ContentStatus = ludus::content::Status;
constexpr logging::LogCategory MIDI{"Midi"};
constexpr std::string_view PROJECT_ROOT = ".";
constexpr std::string_view DEFAULT_CONTENT = "content";
constexpr int EXIT_FAILED = 1;
constexpr int EXIT_RETRY = 3;

bool ParseGain(std::string_view text, ImportRequest& inoutRequest) noexcept
{
    uint64 value = 0;
    if (ParseUint64(text.data(), text.size(), value) != NumberParseStatus::Success || value > UNITY_GAIN)
    {
        LUDUS_LOG_ERROR(MIDI, "Choose an integer master gain from 0 to {}.", UNITY_GAIN);
        return false;
    }
    inoutRequest.Gain = static_cast<uint32>(value);
    inoutRequest.HasGain = true;
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the argument order of the command line.
bool ParseOption(std::string_view name, std::string_view value, ImportRequest& inoutRequest) noexcept
{
    if (name == "--gain")
    {
        return ParseGain(value, inoutRequest);
    }
    std::string_view* targetOrNull = name == "--id"        ? &inoutRequest.Id
                                     : name == "--content" ? &inoutRequest.Content
                                     : name == "--bank"    ? &inoutRequest.Bank
                                                           : nullptr;
    if (targetOrNull == nullptr || value.empty() == true)
    {
        LUDUS_LOG_ERROR(MIDI, "Unknown option or empty value: {}", name);
        return false;
    }
    *targetOrNull = value;
    return true;
}

bool ParseRequest(int count, char** arguments, ImportRequest& outRequest) noexcept
{
    for (int i = 0; i < count; ++i)
    {
        const std::string_view argument = arguments[i];
        if (argument == "--dry-run")
        {
            outRequest.IsDryRun = true;
        }
        else if (argument == "--accept-renderer")
        {
            outRequest.ShouldAcceptRenderer = true;
        }
        else if (argument.starts_with("--") == true)
        {
            if (i + 1 == count)
            {
                LUDUS_LOG_ERROR(MIDI, "Supply a value after {}.", argument);
                return false;
            }
            if (ParseOption(argument, arguments[++i], outRequest) == false)
            {
                return false;
            }
        }
        else if (outRequest.Score.empty() == true && argument.empty() == false)
        {
            outRequest.Score = argument;
        }
        else
        {
            LUDUS_LOG_ERROR(MIDI, "Supply one MIDI file. Unexpected argument: {}", argument);
            return false;
        }
    }
    return outRequest.Id.empty() == false;
}

int ReportFailure(const source_import::ImportOutcome& outcome) noexcept
{
    LUDUS_LOG_ERROR(MIDI, "Import stopped while {}. {}", GetStageName(outcome.Stage), outcome.Message.GetView());
    if (outcome.Guidance.IsEmpty() == false)
    {
        LUDUS_LOG_ERROR(MIDI,
                        "{} Or edit the saved loop in that definition, then retry the same command.",
                        outcome.Guidance.GetView());
    }
    return outcome.Result == ContentStatus::Conflict ? EXIT_RETRY : EXIT_FAILED;
}

void ReportCandidate(const ImportRequest& request, const ImportReport& report) noexcept
{
    const Recipe& settings = report.Settings;
    LUDUS_LOG_INFO(MIDI,
                   "Score {} ({})",
                   request.Score.empty() == true ? std::string_view("saved") : request.Score,
                   FormatDigest(settings.Score).View());
    LUDUS_LOG_INFO(MIDI,
                   "Bank {} ({}), {} samples, gain {}, renderer {}",
                   settings.IsStarterBank == true ? STARTER_BANK_NAME
                   : request.Bank.empty() == true ? std::string_view("saved")
                                                  : request.Bank,
                   FormatDigest(settings.Bank).View(),
                   settings.Samples.GetSize(),
                   settings.Gain,
                   settings.Renderer);
    LUDUS_LOG_INFO(MIDI,
                   "Output {} of {} frames, {} of {} bytes, peak {}",
                   settings.Frames,
                   MAX_FRAMES,
                   WAV_HEADER_BYTES + settings.Frames * FRAME_BYTES,
                   BROWSER_ENCODED_CAP_BYTES,
                   report.Render.Peak);
    if (report.HasPrevious == true)
    {
        LUDUS_LOG_INFO(MIDI,
                       "Previous render {} frames, renderer {}, {} audio",
                       report.Previous.Frames,
                       report.Previous.Renderer,
                       report.IsReproduced == true ? std::string_view("identical") : std::string_view("different"));
    }
    if (report.Render.UnmatchedReleases != 0)
    {
        LUDUS_LOG_WARN(MIDI, "Check {} unmatched note-offs in the source.", report.Render.UnmatchedReleases);
    }
    LUDUS_LOG_INFO(MIDI, "Key {}", FormatDigest(report.Key).View());
}
} // namespace

int RunImport(int count, char** arguments) noexcept
{
    ImportRequest request;
    request.Project = PROJECT_ROOT;
    request.Content = DEFAULT_CONTENT;
    if (ParseRequest(count, arguments, request) == false)
    {
        LUDUS_LOG_ERROR(MIDI,
                        "Usage: ludus-midi import [score.mid] --id source/name [--content content] "
                        "[--bank starter-v1|bank.json] [--gain 0-1000] [--dry-run] [--accept-renderer]");
        return EXIT_FAILED;
    }
    const ImportReport report = ImportScore(request);
    if (report.Outcome.Result != ContentStatus::Ok)
    {
        return ReportFailure(report.Outcome);
    }
    ReportCandidate(request, report);
    if (request.IsDryRun == true)
    {
        LUDUS_LOG_INFO(MIDI, "Dry run for {}. No file changed.", request.Id);
    }
    else
    {
        LUDUS_LOG_INFO(MIDI, "Imported {} at {}", request.Id, report.Path.View());
    }
    return 0;
}
} // namespace ludus::audio::midi::internal
