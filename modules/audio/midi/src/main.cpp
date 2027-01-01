#include "internal/import_command.h"

#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <ludus/audio/midi/render.h>
#include <ludus/audio/midi/score.h>
#include <ludus/content/content.h>
#include <ludus/content/limits.h>

#include <string_view>

namespace
{
using namespace ludus::audio::midi;
using namespace ludus::foundation;
namespace content = ludus::content;
constexpr logging::LogCategory MIDI{"Midi"};
constexpr int OUTPUT = 3;
constexpr int BANK = 4;
constexpr int GAIN = 5;

int Report(const Diagnostic& error) noexcept
{
    if (error.Source.Track != MAX_TRACKS)
    {
        LUDUS_LOG_ERROR(MIDI,
                        "Track {} tick {} byte {}",
                        error.Source.Track,
                        error.Source.Tick,
                        error.Source.ByteOffset);
    }
    if (error.Allowed != 0)
    {
        LUDUS_LOG_ERROR(MIDI, "{} Required {} allowed {}", error.Repair, error.Required, error.Allowed);
    }
    else
    {
        LUDUS_LOG_ERROR(MIDI, "{}", error.Repair);
    }
    return 1;
}

int Run(int count, char** arguments) noexcept
{
    constexpr int VERB_COUNT = 2;
    if (count >= VERB_COUNT && std::string_view(arguments[1]) == "import")
    {
        return internal::RunImport(count - VERB_COUNT, arguments + VERB_COUNT);
    }
    if (count <= OUTPUT || count > GAIN + 1 || std::string_view(arguments[1]) != "render")
    {
        LUDUS_LOG_ERROR(MIDI, "Usage: ludus-midi render score.mid new.wav [starter-v1|bank.json] [gain 0-1000]");
        LUDUS_LOG_ERROR(MIDI, "Or: ludus-midi import score.mid --id source/name [options]");
        return 1;
    }
    RenderOptions options;
    if (count > GAIN)
    {
        const std::string_view gain = arguments[GAIN];
        uint64 value = 0;
        if (ParseUint64(gain.data(), gain.size(), value) != NumberParseStatus::Success || value > UNITY_GAIN)
        {
            LUDUS_LOG_ERROR(MIDI, "Choose an integer master gain from 0 to 1000.");
            return 1;
        }
        options.Gain = static_cast<uint32>(value);
    }
    Bank bank;
    if (count <= BANK || std::string_view(arguments[BANK]) == "starter-v1")
    {
        const Diagnostic result = MakeStarterBank(bank);
        if (result.Result != Status::Ok)
        {
            return Report(result);
        }
    }
    else
    {
        content::Bytes manifest;
        if (content::ReadFile(".", arguments[BANK], content::MAX_DOCUMENT_BYTES, manifest) != content::Status::Ok)
        {
            LUDUS_LOG_ERROR(MIDI, "Choose starter-v1 or a readable bank JSON file below the working directory.");
            return 1;
        }
        const Diagnostic result = ReadBank({".", 1}, MakeBorrowedView(manifest.Data()), bank);
        if (result.Result != Status::Ok)
        {
            LUDUS_LOG_ERROR(MIDI,
                            "Check {} at row {} or byte {}.",
                            arguments[BANK],
                            result.Source.Ordinal,
                            result.Source.ByteOffset);
            return Report(result);
        }
    }
    content::Bytes file;
    if (content::ReadFile(".", arguments[2], MAX_FILE_BYTES, file) != content::Status::Ok)
    {
        LUDUS_LOG_ERROR(MIDI, "Choose a readable project-relative MIDI file of at most {} bytes.", MAX_FILE_BYTES);
        return 1;
    }
    Score score;
    const Diagnostic read = ReadScore(MakeBorrowedView(file.Data()), score);
    if (read.Result != Status::Ok)
    {
        return Report(read);
    }
    Array<uint8> wav;
    const RenderReport render = RenderScore(score, bank, wav, options);
    if (render.Error.Result != Status::Ok)
    {
        if (render.Channel != 0)
        {
            LUDUS_LOG_ERROR(MIDI,
                            "Channel {} bank {} program or drum key {}",
                            render.Channel,
                            render.BankNumber,
                            render.Number);
        }
        if (render.SuggestedGain < options.Gain)
        {
            LUDUS_LOG_ERROR(MIDI, "Peak {}. Retry with gain {}.", render.Peak, render.SuggestedGain);
        }
        return Report(render.Error);
    }
    if (content::SaveFile(".", arguments[OUTPUT], MakeSpan(wav), nullptr) != content::Status::Ok)
    {
        LUDUS_LOG_ERROR(MIDI, "Choose a new relative WAV filename under an existing writable directory.");
        return 1;
    }
    if (render.UnmatchedReleases != 0)
    {
        LUDUS_LOG_WARN(MIDI, "Check {} unmatched note-offs in the source.", render.UnmatchedReleases);
    }
    LUDUS_LOG_INFO(MIDI,
                   "Renderer {} wrote {} frames, peak {}. {} / {}",
                   RENDERER_VERSION,
                   render.Frames,
                   render.Peak,
                   bank.Origin.View(),
                   bank.Terms.View());
    return 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    using namespace ludus::foundation::logging;
    LogConfig config;
    config.EnableFile = false;
    config.EnableDebugger = false;
    if (LogSystem::Initialize(config).Status != LogStatus::Ok)
    {
        return 2;
    }
    const int result = Run(argumentCount, arguments);
    LogSystem::Shutdown();
    return result;
}
