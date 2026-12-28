#include "internal/application.h"
#if defined(LUDUS_WORLD_CRASH_CAPTURE)
#    include "world_crash_reporting.h"
#endif
#include <ludus/content/sprite_atlas/sprite_atlas.h>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/pack.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/memory/owned_object.hpp>
#include <ludus/foundation/profiling/memory_gauges.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/profiling/trace_system.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/frame_pacing.h>
#include <string_view>
namespace
{
using ludus::foundation::StaticArray;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using ludus::world_demo::LEVEL_TEXT_CAPACITY_BYTES;
using LevelBytes = StaticArray<char, LEVEL_TEXT_CAPACITY_BYTES>;
namespace filesystem = ludus::foundation::filesystem;
namespace timing = ludus::foundation::time;

struct LevelReadTiming
{
    timing::Timestamp OpenStart;
    timing::Timestamp ReadStart;
    timing::Timestamp ReadEnd;
    timing::Timestamp ValidationEnd;
};

// Names the two paths of one --level/--level-pack request so callers cannot swap them.
struct LevelSourcePaths
{
    // Native file: the level text, or the pack that contains it.
    std::string_view NativePath;
    // Path inside the pack; empty when NativePath is the level text itself.
    std::string_view PackedPath;
};

bool ReadLevelSource(const LevelSourcePaths& paths,
                     LevelBytes& outBytes,
                     usize& outSize,
                     LevelReadTiming& outTiming,
                     filesystem::ProviderHandle& outStorage) noexcept
{
    const std::string_view nativePath = paths.NativePath;
    const std::string_view packedPath = paths.PackedPath;
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    const usize separator = nativePath.find_last_of("/\\");
#else
    const usize separator = nativePath.find_last_of('/');
#endif
    const std::string_view root =
        separator == std::string_view::npos ? std::string_view(".") : nativePath.substr(0, separator + 1);
    const std::string_view leaf = separator == std::string_view::npos ? nativePath : nativePath.substr(separator + 1);
    outTiming.OpenStart = timing::Now();
    filesystem::ProviderHandle storage;
    if (filesystem::CreateDirectoryProvider(root, storage).Succeeded() == false)
    {
        return false;
    }
    if (packedPath.empty() == false)
    {
        filesystem::ProviderHandle pack;
        if (filesystem::CreatePackProvider(storage, leaf, {}, pack).Succeeded() == false)
        {
            return false;
        }
        storage = ludus::foundation::Move(pack);
    }
    const filesystem::Provider* providerOrNull = storage.Get();
    filesystem::ProviderFile* fileOrNull = nullptr;
    const std::string_view path = packedPath.empty() == true ? leaf : packedPath;
    if (providerOrNull == nullptr || providerOrNull->OpenRead(path, fileOrNull).Succeeded() == false)
    {
        return false;
    }
    ludus::foundation::core::UniquePtr<filesystem::ProviderFile> file(fileOrNull);
    const ludus::foundation::uint64 size = file->Size();
    if (size == 0 || size > LEVEL_TEXT_CAPACITY_BYTES)
    {
        return false;
    }
    const usize byteCount = static_cast<usize>(size);
    outTiming.ReadStart = timing::Now();
    const filesystem::ReadResult read = file->ReadAt(0, {reinterpret_cast<uint8*>(outBytes.GetData()), byteCount});
    outTiming.ReadEnd = timing::Now();
    if (read.Outcome.Succeeded() == false || read.BytesRead != byteCount)
    {
        return false;
    }
    outStorage = ludus::foundation::Move(storage);
    outSize = byteCount;
    return true;
}

// Complete bytes of a World's own sprite atlas; the application's atlas view borrows them through Shutdown.
using AtlasBytes = ludus::foundation::Array<uint8>;

// Reads and checks the sprites a World asks for, from the directory or pack that held the World. Every rejection is
// reported here with its repair and stops the launch before a window opens. An empty outBytes selects the built-in
// atlas. Its own frame keeps the decoded Level off main's stack, like IsLevelValid.
LUDUS_NOINLINE bool TryLoadLevelSprites(std::string_view text,
                                        const LevelSourcePaths& paths,
                                        const filesystem::Provider& storage,
                                        AtlasBytes& outBytes,
                                        ludus::content::sprite_atlas::SpriteAtlasView& outAtlas) noexcept
{
    using namespace ludus::world_demo;
    Level level;
    if (ReadLevel(text, level).Error != LevelError::None)
    {
        return false;
    }
    LevelSpriteMessage message;
    ludus::foundation::BorrowedView<const uint8> bytes = GetBuiltinSpriteAtlas();
    if (level.SpriteAtlas.View().empty() == false)
    {
        // Relative to the World: a pack entry's directory, or the World file's, which is the provider's root.
        const usize separator = paths.PackedPath.find_last_of('/');
        const std::string_view directory =
            separator == std::string_view::npos ? std::string_view{} : paths.PackedPath.substr(0, separator + 1);
        ludus::foundation::Array<char> path;
        filesystem::ProviderFile* fileOrNull = nullptr;
        const std::string_view name = level.SpriteAtlas.View();
        const bool isOpen = path.TryAddRange({directory.data(), directory.size()}) == true &&
                            path.TryAddRange({name.data(), name.size()}) == true &&
                            storage.OpenRead({path.GetData(), path.GetSize()}, fileOrNull).Succeeded() == true;
        ludus::foundation::core::UniquePtr<filesystem::ProviderFile> file(fileOrNull);
        const ludus::foundation::uint64 size = isOpen == true ? file->Size() : 0;
        if (size == 0 || size > ludus::content::sprite_format::MAX_ATLAS_BYTES ||
            outBytes.TryResize(static_cast<usize>(size)) == false)
        {
            DescribeUnreadableSpriteAtlas(level.SpriteAtlas, message);
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "{}", message.GetView());
            return false;
        }
        const filesystem::ReadResult read = file->ReadAt(0, {outBytes.GetData(), outBytes.GetSize()});
        if (read.Outcome.Succeeded() == false || read.BytesRead != outBytes.GetSize())
        {
            DescribeUnreadableSpriteAtlas(level.SpriteAtlas, message);
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "{}", message.GetView());
            return false;
        }
        bytes = {outBytes.GetData(), outBytes.GetSize()};
    }
    if (TryReadLevelSprites(level, bytes, outAtlas, message) == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "{}", message.GetView());
        return false;
    }
    return true;
}

// Validates in its own frame: the decoded Level must not stay on main's stack under Application::Start.
LUDUS_NOINLINE bool IsLevelValid(std::string_view text) noexcept
{
    ludus::world_demo::Level checked;
    return ludus::world_demo::ReadLevel(text, checked).Error == ludus::world_demo::LevelError::None;
}

#if LUDUS_TARGET_OS != LUDUS_OS_WEB
bool LogStartupReport([[maybe_unused]] const ludus::world_demo::Application& application,
                      [[maybe_unused]] const LevelReadTiming& readTiming,
                      [[maybe_unused]] timing::Timestamp startupStart,
                      [[maybe_unused]] usize size,
                      [[maybe_unused]] std::string_view entry) noexcept
{
    if (application.GetPresentedFrames() != 1)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "Packed World startup ended before its first presentation.");
        return false;
    }
    LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                   "FS-R2 startup: open_start_ns={} read_start_ns={} read_end_ns={} validation_end_ns={} "
                   "world_ready_ns={} renderer_ready_ns={} present_ns={} load_request_ns={} quad_ready_ns={} "
                   "offset=0 bytes={} entry={}",
                   readTiming.OpenStart.Nanoseconds - startupStart.Nanoseconds,
                   readTiming.ReadStart.Nanoseconds - startupStart.Nanoseconds,
                   readTiming.ReadEnd.Nanoseconds - startupStart.Nanoseconds,
                   readTiming.ValidationEnd.Nanoseconds - startupStart.Nanoseconds,
                   application.GetFirstWorldActivation().Nanoseconds - startupStart.Nanoseconds,
                   application.GetFirstRendererReady().Nanoseconds - startupStart.Nanoseconds,
                   application.GetLastPresentReturn().Nanoseconds - startupStart.Nanoseconds,
                   application.GetInitialLoadRequestDuration().Nanoseconds,
                   application.GetQuadReadyDuration().Nanoseconds,
                   size,
                   entry);
    return true;
}
#endif

constexpr ludus::foundation::uint64 HEADLESS_DEFAULT_TICKS = 120;
constexpr ludus::foundation::usize MAX_TRACE_PATH_BYTES = 4096;

// Every rejected argument is reported with the option and the values it accepts, so the exit code is never the
// only clue. Thanks to David H. Eberly, "3D Game Engine Architecture: Engineering Real-Time Applications with Wild
// Magic", Morgan Kaufmann, 2005, section 8.1.1 "Processing Command Line Parameters", pp. 603-607, for separating
// an option without its argument, an argument out of range and an unexpected argument. Departure: the player
// reports the first such argument at once; it neither records errors for a later GetLastError query nor defers
// unknown arguments to an ExcessArguments pass, and it keeps its explicit option loop rather than a parser class.
constexpr std::string_view PLAYER_OPTIONS =
    "Use --headless, --follow-camera, --sequence, --frames N, --frame-rate N, --pacing-report, --pacing-trace, "
    "--pacing-slowdown, --startup-report, "
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    "--gameplay-audio DIRECTORY, --room-cues scan|list|both, --cue-companion static|active|visual, --empty-tone, "
    "--cue-sound overlap|short|long, "
#endif
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    "--live-graph DIRECTORY, "
#endif
    "--trace-output PATH, --level FILE, --level-pack PACK ENTRY, --spawn-dust-fixture or --spawn-dust-baseline.";

// The accepted form of an option that takes values, or empty for a flag or an unknown argument.
[[nodiscard]] std::string_view GetOptionValueForm(std::string_view option) noexcept
{
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (option == "--gameplay-audio")
    {
        return "--gameplay-audio DIRECTORY";
    }
    if (option == "--room-cues")
    {
        return "--room-cues scan|list|both";
    }
    if (option == "--cue-companion")
    {
        return "--cue-companion static|active|visual";
    }
    if (option == "--cue-sound")
    {
        return "--cue-sound overlap|short|long";
    }
#endif
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    if (option == "--live-graph")
    {
        return "--live-graph DIRECTORY";
    }
#endif
    if (option == "--frames")
    {
        return "--frames N";
    }
    if (option == "--frame-rate")
    {
        return "--frame-rate N";
    }
    if (option == "--trace-output")
    {
        return "--trace-output PATH";
    }
    if (option == "--level")
    {
        return "--level FILE";
    }
    if (option == "--level-pack")
    {
        return "--level-pack PACK ENTRY";
    }
    return {};
}

// How many arguments follow an option that GetOptionValueForm describes.
[[nodiscard]] ludus::foundation::int32 GetOptionValueCount(std::string_view option) noexcept
{
    return option == "--level-pack" ? 2 : 1;
}
// Windowed --pacing-report runs retain records for startup and loading iterations beyond --frames.
constexpr ludus::foundation::usize PACING_REPORT_EXTRA_RECORDS = 1024;
void LogDistribution([[maybe_unused]] std::string_view name,
                     [[maybe_unused]] const ludus::world_demo::IntervalDistribution& distribution) noexcept
{
    LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                   "Pacing {} ns: count={} min={} p50={} p90={} p99={} max={} mean={}",
                   name,
                   distribution.Count,
                   distribution.Minimum,
                   distribution.Median,
                   distribution.Percentile90,
                   distribution.Percentile99,
                   distribution.Maximum,
                   distribution.Mean);
}
// Thanks to Alen Ladavac, "The Elusive Frame Timing", GDC 2018, slides 21–51.
// https://gpuopen.com/download/gdc_2018_tutorial_elusive_frame_timing.pptx
// Preserve order and holes alongside the histograms (HR-01).
[[maybe_unused]] const char* GetObservationName(ludus::graphics::rhi::PresentationState state) noexcept
{
    using ludus::graphics::rhi::PresentationState;
    switch (state)
    {
        case PresentationState::Available:
            return "available";
        case PresentationState::Pending:
            return "pending";
        case PresentationState::Unavailable:
            return "unavailable";
        case PresentationState::Dropped:
            return "dropped";
        case PresentationState::Failed:
            return "failed";
    }
    return "unknown";
}
// --pacing-report: log the outcome counts and distributions of one run (see the evidence page).
bool LogPacingReport(const ludus::world_demo::PacingReport& report, bool shouldTrace) noexcept
{
    ludus::world_demo::PacingSummary summary;
    if (report.Summarize(summary) == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "Could not summarize the pacing report");
        return false;
    }
    LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                   "Pacing frames={} waited={} late={} rescheduled={} presentation-paced={} other={} "
                   "early-wakes={} dropped={}",
                   summary.Frames,
                   summary.Waited,
                   summary.Late,
                   summary.Rescheduled,
                   summary.PresentationPaced,
                   summary.Other,
                   summary.EarlyWakes,
                   report.GetDroppedRecords());
    LogDistribution("wake lateness", summary.WakeLateness);
    LogDistribution("frame start interval", summary.FrameStart);
    LogDistribution("present return interval", summary.PresentReturn);
    LogDistribution("presented interval", summary.Presented);
    LogDistribution("refresh interval", summary.Refresh);
    LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE, "Pacing variable refresh samples={}", summary.VariableRefresh);
    if (shouldTrace == true)
    {
        for ([[maybe_unused]] const ludus::world_demo::PacingRecord& record : report.GetRecords())
        {
            LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                           "Pacing trace sequence={} submission={} start_ns={} return_ns={} state={} display_ns={} "
                           "refresh_ns={} variable={}",
                           record.Display.Sequence,
                           record.Display.Submission,
                           record.CpuStart.Nanoseconds,
                           record.PresentReturn.Nanoseconds,
                           GetObservationName(record.Display.State),
                           record.Display.PresentedTime.Nanoseconds,
                           record.Display.RefreshInterval.Nanoseconds,
                           record.Display.IsVariableRefresh);
        }
    }
    return true;
}
// Thanks to Milos Tosic and the MTuner contributors for correlating memory behavior with a timeline
// (https://github.com/RudjiGames/MTuner#features). Use Ludus domain samples at run boundaries here.
// --trace-output arms a FoundationProfiling capture for the whole run. A
// profiling-disabled (Release) build cannot honour it, so the request fails
// instead of silently producing no trace for automated profiling.
bool BeginRequestedTrace(std::string_view traceOutput) noexcept
{
    if (traceOutput.empty() == true)
    {
        return true;
    }
    ludus::foundation::profiling::RegisterThreadForTrace("Main");
    if (ludus::foundation::profiling::BeginCapture() == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "--trace-output requires a profiling-enabled Debug, Development or Profile build");
        return false;
    }
    (void)ludus::foundation::profiling::RecordMemoryGauges();
    return true;
}
bool WriteRequestedTrace(std::string_view traceOutput) noexcept
{
    if (traceOutput.empty() == true)
    {
        return true;
    }
    (void)ludus::foundation::profiling::RecordMemoryGauges();
    ludus::foundation::profiling::EndCapture();
    // Read only by the info log, which a Release build's log level compiles out.
    [[maybe_unused]] const ludus::foundation::profiling::TraceHealth health =
        ludus::foundation::profiling::GetTraceHealth();
    if (ludus::foundation::profiling::ExportPerfettoTrace(traceOutput) == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "Could not write profiling trace {}", traceOutput);
        return false;
    }
    LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                   "Wrote profiling trace {}: events={} dropped={}",
                   traceOutput,
                   health.EventsRecorded,
                   health.EventsDropped);
    return true;
}
} // namespace
#if LUDUS_TARGET_OS == LUDUS_OS_WEB
#    include <emscripten.h>
namespace
{
ludus::world_demo::Application gApplication;
// The browser status element receives the placement digest as two 32-bit halves.
constexpr ludus::foundation::uint32 DIGEST_HIGH_SHIFT = 32;
// The status mode follows the game flow: a held world that is loading its replacement is not paused for the player.
ludus::world_demo::TickMode GetPresentedMode(const ludus::world_demo::Session& session) noexcept
{
    using ludus::world_demo::FlowState;
    using ludus::world_demo::TickMode;
    const FlowState state = session.GetFlowState();
    if (state == FlowState::Faulted || session.Driver.GetMode() == TickMode::Faulted)
    {
        return TickMode::Faulted;
    }
    return state == FlowState::Paused ? TickMode::Paused : TickMode::Playing;
}
// clang-format off
EM_JS(bool, FollowCameraRequested, (), {
    return new URLSearchParams(location.search).get('camera') === 'follow';
});
EM_JS(bool, SequenceRequested, (), {
    return new URLSearchParams(location.search).get('camera') === 'sequence';
});
EM_JS(void, Present, (ludus::foundation::uint32 state, ludus::foundation::uint32 mode, ludus::foundation::uint32 backend, ludus::foundation::uint32 tick, ludus::foundation::float32 x, ludus::foundation::float32 y, ludus::foundation::uint32 placements, ludus::foundation::uint32 digestHigh, ludus::foundation::uint32 digestLow), {
    const status = document.getElementById('status');
    status.dataset.state = ['stopped','loading','playing','failed'][state];
    status.dataset.mode = ['playing','paused','faulted'][mode];
    status.dataset.backend = ['vulkan','webgpu','webgl2'][backend];
    status.dataset.tick = tick; status.dataset.x = x; status.dataset.y = y;
    status.dataset.placements = placements;
    status.dataset.scatter = (digestHigh >>> 0).toString(16).padStart(8, '0') + (digestLow >>> 0).toString(16).padStart(8, '0'); // ludus-style: magic-number JavaScript hexadecimal formatting of the two 32-bit digest halves
    status.textContent = state == 3 ? 'Graphics could not start. Reload to retry.' : mode == 2 ? 'Simulation stopped. Press R to restart.' : mode == 1 ? 'Paused. N steps one tick; P resumes.' : 'WASD moves. Space attacks. P pauses. R restarts.';
});
// clang-format on
void Frame() noexcept
{
    const auto state = gApplication.Frame();
    const auto& session = gApplication.GetSession();
    const auto player = session.World().FindAuthored("player-start");
    const auto* transform = session.World().Transforms().Find(player);
    // The placement digest lets the browser harness compare the room's scatter with the native fixture.
    const ludus::foundation::uint64 digest = session.World().GetPlacementDigest();
    Present(static_cast<ludus::foundation::uint32>(state),
            static_cast<ludus::foundation::uint32>(GetPresentedMode(session)),
            static_cast<ludus::foundation::uint32>(gApplication.GetSelectedBackend()),
            static_cast<ludus::foundation::uint32>(session.World().GetTick()),
            transform != nullptr ? transform->Current.X : 0,
            transform != nullptr ? transform->Current.Y : 0,
            static_cast<ludus::foundation::uint32>(session.World().GetPlacements().size()),
            static_cast<ludus::foundation::uint32>(digest >> DIGEST_HIGH_SHIFT),
            static_cast<ludus::foundation::uint32>(digest));
}
} // namespace
#endif
int main(int argc, char** argv)
{
    using namespace ludus::world_demo;
    [[maybe_unused]] const timing::Timestamp startupStart = timing::Now();
    ludus::foundation::logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    ludus::foundation::logging::LogSystem::Initialize(config);
    // Every explicit error exit must join the logging flush worker too.
    struct LoggerCleanup final
    {
        ~LoggerCleanup() noexcept
        {
            ludus::foundation::logging::LogSystem::Shutdown();
        }
    } cleanup;
#if defined(LUDUS_WORLD_CRASH_CAPTURE)
    const bool canSubmit = argc > 1 && std::string_view(argv[1]) == "--send-crash-reports";
    if (canSubmit == true)
    {
        --argc;
        ++argv;
    }
    using ludus::editor::CrashPurpose;
    CrashPurpose purpose = CrashPurpose::Normal;
#    if LUDUS_WORLD_CRASH_QUALIFICATION
    if (argc == 2 && std::string_view(argv[1]) == "--qualify-world-crash")
    {
        purpose = CrashPurpose::Qualification;
    }
#    endif
    if (StartWorldCrashReporting(canSubmit, purpose) == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "World crash reporting unavailable. Check the packaged handler and writable profile. "
                        "Sending requires a configured destination. Omit --send-crash-reports to play locally.");
        if (canSubmit == true)
        {
            return 1;
        }
    }
#    if LUDUS_WORLD_CRASH_QUALIFICATION
    else if (purpose == CrashPurpose::Qualification)
    {
        TriggerWorldQualificationCrash();
    }
#    endif
#endif
    // --level is an explicit bounded read. The same codec validates Editor and
    // runtime; loading never rewrites, builds or repairs the source project.
    // Static storage: the 64 KiB buffer on main's frame left the browser build's
    // 256 KiB stack too little for Application::Start and overflowed it.
    static LevelBytes levelBytes;
    usize levelSize = 0;
    LevelReadTiming levelReadTiming;
    filesystem::ProviderHandle levelStorage;
    AtlasBytes atlasBytes;
    ludus::content::sprite_atlas::SpriteAtlasView spriteAtlas;
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    CueOptions cueOptions;
    std::string_view gameplayAudioRoot;
#endif
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    std::string_view liveGraphDirectory;
#endif
    std::string_view startupPackEntry;
    bool isStartupReported = false;
    SpawnDustFixture spawnDustFixture = SpawnDustFixture::Off;
    bool headless = false;
    bool shouldFollowPlayer = false;
    bool shouldPlaySequence = false;
    uint64 frameLimit = 0;
    uint64 frameRateLimit = 0;
    bool isPacingReported = false;
    bool shouldTracePacing = false;
    bool shouldSlowPacing = false;
    std::string_view traceOutput;
    for (int argument = 1; argument < argc; ++argument)
    {
        const std::string_view flag(argv[argument]);
        const std::string_view valueForm = GetOptionValueForm(flag);
        if (valueForm.empty() == false && argument + GetOptionValueCount(flag) >= argc)
        {
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "{} is missing its value. Use {}.", flag, valueForm);
            return 1;
        }
        if (flag == "--headless")
        {
            headless = true;
        }
#if defined(LUDUS_WORLD_LIVE_GRAPH)
        else if (flag == "--live-graph")
        {
            const std::string_view directory(argv[++argument]);
            if (directory.empty() == true || liveGraphDirectory.empty() == false)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "Use --live-graph DIRECTORY once with the directory containing main.lurgrt.");
                return 1;
            }
            liveGraphDirectory = directory;
        }
#endif
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
        else if (flag == "--gameplay-audio")
        {
            const std::string_view directory(argv[++argument]);
            if (directory.empty() == true || gameplayAudioRoot.empty() == false)
            {
                LUDUS_LOG_ERROR(logging::LOG_CORE,
                                "Use --gameplay-audio DIRECTORY once with the directory containing catalog.json.");
                return 1;
            }
            gameplayAudioRoot = directory;
        }
        else if (flag == "--empty-tone")
        {
            cueOptions.HasEmptyTone = true;
        }
        else if (flag == "--room-cues" || flag == "--cue-companion" || flag == "--cue-sound")
        {
            const std::string_view choice(argv[++argument]);
            if (flag == "--room-cues" && choice == "scan")
            {
                cueOptions.Mode = CueMode::Scan;
            }
            else if (flag == "--room-cues" && choice == "list")
            {
                cueOptions.Mode = CueMode::List;
            }
            else if (flag == "--room-cues" && choice == "both")
            {
                cueOptions.Mode = CueMode::Both;
            }
            else if (flag == "--cue-companion" && choice == "static")
            {
                cueOptions.Companion = CueCompanion::Static;
            }
            else if (flag == "--cue-companion" && choice == "active")
            {
                cueOptions.Companion = CueCompanion::Active;
            }
            else if (flag == "--cue-companion" && choice == "visual")
            {
                cueOptions.Companion = CueCompanion::VisualOnly;
            }
            else if (flag == "--cue-sound" && choice == "overlap")
            {
                cueOptions.Sound = RoomSound::Overlap;
            }
            else if (flag == "--cue-sound" && choice == "short")
            {
                cueOptions.Sound = RoomSound::ShortGap;
            }
            else if (flag == "--cue-sound" && choice == "long")
            {
                cueOptions.Sound = RoomSound::LongGap;
            }
            else
            {
                LUDUS_LOG_ERROR(logging::LOG_CORE, "Invalid choice '{}'. Use {}.", choice, valueForm);
                return 1;
            }
        }
#endif
        else if (flag == "--follow-camera")
        {
            shouldFollowPlayer = true;
        }
        else if (flag == "--sequence")
        {
            shouldPlaySequence = true;
        }
        else if (flag == "--spawn-dust-fixture" || flag == "--spawn-dust-baseline")
        {
            spawnDustFixture = flag == "--spawn-dust-fixture" ? SpawnDustFixture::Visible : SpawnDustFixture::Baseline;
        }
        else if (flag == "--frames")
        {
            const std::string_view text(argv[++argument]);
            if (ParseUint64(text.data(), text.size(), frameLimit) != NumberParseStatus::Success || frameLimit == 0)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "--frames needs a whole number of at least 1, not '{}'.",
                                text);
                return 1;
            }
        }
        else if (flag == "--frame-rate")
        {
            // Zero means uncapped internally. An explicit --frame-rate must be positive.
            const std::string_view text(argv[++argument]);
            if (ParseUint64(text.data(), text.size(), frameRateLimit) != NumberParseStatus::Success ||
                frameRateLimit == 0 || frameRateLimit > ludus::platform::MAXIMUM_LOOP_FRAMES_PER_SECOND)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "--frame-rate needs a whole number from 1 to {} frames per second, not '{}'.",
                                ludus::platform::MAXIMUM_LOOP_FRAMES_PER_SECOND,
                                text);
                return 1;
            }
        }
        else if (flag == "--startup-report")
        {
            // The build's log level is a constant; `if constexpr` with an else keeps MSVC's
            // constant-condition (C4127) and unreachable-code (C4702) warnings quiet.
            if constexpr (LUDUS_COMPILED_LOG_LEVEL > LUDUS_LOG_LEVEL_INFO)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "--startup-report requires a build that includes info logging.");
                return 1;
            }
            else
            {
                isStartupReported = true;
            }
        }
        else if (flag == "--pacing-trace" || flag == "--pacing-slowdown")
        {
            shouldSlowPacing = shouldSlowPacing == true || flag == "--pacing-slowdown";
            shouldTracePacing = true;
            isPacingReported = true;
        }
        else if (flag == "--pacing-report")
        {
            isPacingReported = true;
        }
        else if (flag == "--trace-output")
        {
            traceOutput = std::string_view(argv[++argument]);
            if (traceOutput.empty() == true || traceOutput.size() > MAX_TRACE_PATH_BYTES)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "--trace-output needs a path of 1 to {} bytes; this one has {}.",
                                MAX_TRACE_PATH_BYTES,
                                traceOutput.size());
                return 1;
            }
        }
        else if (flag == "--level" || flag == "--level-pack")
        {
            if (levelSize != 0)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "{} repeats the level choice. Supply --level or --level-pack once.",
                                flag);
                return 1;
            }
            const std::string_view path(argv[++argument]);
            if (path.empty() == true || path.size() > filesystem::MAX_ROOT_BYTES)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "{} needs a file path of 1 to {} bytes; this one has {}.",
                                flag,
                                filesystem::MAX_ROOT_BYTES,
                                path.size());
                return 1;
            }
            std::string_view packedPath;
            if (flag == "--level-pack")
            {
                packedPath = argv[++argument];
                if (filesystem::ValidPath(packedPath) == false)
                {
                    LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                    "--level-pack needs an entry path inside the pack, such as "
                                    "first-room.world.json, not '{}'.",
                                    packedPath);
                    return 1;
                }
            }
            if (ReadLevelSource({ .NativePath = path, .PackedPath = packedPath },
                                levelBytes,
                                levelSize,
                                levelReadTiming,
                                levelStorage) == false)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "Cannot read level '{}' from '{}'. Check the path or rebuild the level pack.",
                                packedPath,
                                path);
                return 1;
            }
            if (IsLevelValid({levelBytes.GetData(), levelSize}) == false)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "Invalid level data in '{}'. Validate the authored World and rebuild its pack.",
                                path);
                return 1;
            }
            if (TryLoadLevelSprites({levelBytes.GetData(), levelSize},
                                    { .NativePath = path, .PackedPath = packedPath },
                                    *levelStorage.Get(),
                                    atlasBytes,
                                    spriteAtlas) == false)
            {
                return 1;
            }
            levelReadTiming.ValidationEnd = timing::Now();
            startupPackEntry = packedPath;
        }
        else
        {
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "Unknown option '{}'. {}", flag, PLAYER_OPTIONS);
            return 1;
        }
    }
    if (shouldPlaySequence == true && (headless == true || shouldFollowPlayer == true))
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE, "Run --sequence without --headless or --follow-camera.");
        return 1;
    }
    const CameraMode cameraMode = shouldPlaySequence == true   ? CameraMode::Sequence
                                  : shouldFollowPlayer == true ? CameraMode::Follow
                                                               : CameraMode::Fixed;
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (gameplayAudioRoot.empty() == false && (headless == true || cueOptions.Mode != CueMode::Off))
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE, "Run --gameplay-audio DIRECTORY in a native window without --room-cues.");
        return 1;
    }
    if (cueOptions.Mode == CueMode::Off &&
        (cueOptions.HasEmptyTone == true || cueOptions.Companion != CueCompanion::Off ||
         cueOptions.Sound != RoomSound::Quiet))
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE, "Select --room-cues scan or --room-cues list before adding cue options.");
        return 1;
    }
    if (cueOptions.Mode != CueMode::Off &&
        (headless == true || cameraMode != CameraMode::Fixed || startupPackEntry.empty() == true ||
         spawnDustFixture != SpawnDustFixture::Off))
    {
        LUDUS_LOG_ERROR(
            logging::LOG_CORE,
            "Run --room-cues in a fixed native window with --level-pack PACK room.world.json and no Spawn fixture.");
        return 1;
    }
    if (cueOptions.Companion == CueCompanion::VisualOnly &&
        (cueOptions.Sound != RoomSound::Quiet || cueOptions.HasEmptyTone == true))
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE, "Remove --empty-tone and --cue-sound for the visual-only comparison.");
        return 1;
    }
#endif
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    if (headless == true && liveGraphDirectory.empty() == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "Remove --headless to render with --live-graph.");
        return 1;
    }
#endif
    if (isStartupReported == true &&
        (headless == true || startupPackEntry.empty() == true || frameLimit != 1 || LUDUS_TARGET_OS == LUDUS_OS_WEB))
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "Use --startup-report with --level-pack and --frames 1 in a native window.");
        return 1;
    }
    if (spawnDustFixture != SpawnDustFixture::Off)
    {
        if constexpr (LUDUS_TARGET_OS == LUDUS_OS_WEB)
        {
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                            "The browser build has no Spawn dust fixture. Run it in the native player.");
            return 1;
        }
        else if (headless == true || cameraMode != CameraMode::Fixed)
        {
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                            "Run the Spawn dust fixture in a native window with the default fixed camera.");
            return 1;
        }
    }
    const std::string_view source = levelSize != 0 ? std::string_view(levelBytes.GetData(), levelSize) : ExampleLevel();
#if LUDUS_TARGET_OS == LUDUS_OS_WEB
    // A browser trace leaves MEMFS only through an explicit page download
    // (trace_system.hpp), which this demo does not implement.
    if (headless == false && traceOutput.empty() == false)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "The browser build cannot save a windowed trace. Add --headless or remove --trace-output.");
        return 1;
    }
#endif
#if LUDUS_TARGET_OS == LUDUS_OS_WEB
    // Browsers pace with presentation callbacks and never wait in the frame loop.
    if (frameRateLimit != 0 || isPacingReported == true)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "The browser paces frames itself. Remove --frame-rate, --pacing-report, --pacing-trace and "
                        "--pacing-slowdown.");
        return 1;
    }
#endif
    if (shouldTracePacing == true && headless == true)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                        "Run a pacing trace in a native window without --headless.");
        return 1;
    }
    if (isPacingReported == true)
    {
        if constexpr (LUDUS_COMPILED_LOG_LEVEL > LUDUS_LOG_LEVEL_INFO)
        {
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "Use a build with info logging for pacing reports.");
            return 1;
        }
    }
    // A report needs a bounded run: --frames sets the presented (or headless) frame count.
    PacingReport pacingReport;
    if (isPacingReported == true && frameLimit == 0)
    {
        LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "--pacing-report needs --frames N to bound the run.");
        return 1;
    }
    if (isPacingReported == true &&
        (frameLimit > MAXIMUM_PACING_RECORDS - PACING_REPORT_EXTRA_RECORDS ||
         pacingReport.Reserve(static_cast<usize>(frameLimit) + PACING_REPORT_EXTRA_RECORDS,
                              headless == true ? 0 : static_cast<usize>(frameLimit)) == false))
    {
        LUDUS_LOG_ERROR(
            ludus::foundation::logging::LOG_CORE,
            "Cannot reserve the pacing trace for {} frames. Use --frames with 1 to {} frames or reduce the count.",
            frameLimit,
            MAXIMUM_PACING_RECORDS - PACING_REPORT_EXTRA_RECORDS);
        return 1;
    }
    const ludus::platform::PacingClock pacingClock = ludus::platform::GetSystemPacingClock();
    if (BeginRequestedTrace(traceOutput) == false)
    {
        return 1;
    }
    if (headless)
    {
        // Heap storage: the session holds whole worlds and its tombstone store. On main's frame it left the
        // browser build's 256 KiB stack too little for Application::Start, which never uses this session.
        ludus::foundation::UniquePtr<Session, ludus::foundation::DomainDeleter<Session>> sessionOwner;
        if (ludus::foundation::TryCreateOwned(ludus::foundation::GetSystemAllocationDomain(), sessionOwner) !=
            ludus::foundation::OwnershipStatus::Ok)
        {
            LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE, "Cannot allocate the headless World session.");
            return 1;
        }
        Session& session = *sessionOwner;
        if (session.RequestLoad(source).Error != LevelError::None)
        {
            return 1;
        }
        for (usize step = 0; step < 40 && session.GetLoadStage() != LoadStage::Ready; ++step)
        {
            if (session.PollLoad() != Status::Success)
            {
                return 1;
            }
        }
        if (session.Activate() == false)
        {
            return 1;
        }
        if (traceOutput.empty() == false)
        {
            (void)ludus::foundation::profiling::RecordMemoryGauges();
        }
        // --frames selects the headless tick count; the reference run keeps 120.
        const uint64 tickCount = frameLimit != 0 ? frameLimit : HEADLESS_DEFAULT_TICKS;
        // --frame-rate paces each headless iteration: a graphics-free measurement of operating-system
        // waits. Pacing never changes the ticks run, so the replay hash is unchanged.
        ludus::platform::LoopPacing headlessPacing{ludus::platform::LoopPacingMode::Presentation};
        if (frameRateLimit != 0 && headlessPacing.Configure({ .Limit = static_cast<uint32>(frameRateLimit) }) == false)
        {
            return 1;
        }
        for (uint64 tick = 0; tick < tickCount; ++tick)
        {
            if (session.World().RunTick({ .Axis = {0.5F, 0} }) != Status::Success)
            {
                return 1;
            }
            LUDUS_PROFILE_FRAME();
            if (headlessPacing.HasLimit() == true)
            {
                const ludus::platform::PaceResult pace = headlessPacing.Pace(pacingClock);
                if (isPacingReported == true)
                {
                    pacingReport.Record({ .Pace = pace, .PresentReturn = {}, .HasPresented = false });
                }
            }
        }
        if (isPacingReported == true && LogPacingReport(pacingReport, shouldTracePacing) == false)
        {
            return 1;
        }
        LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                       "Headless reference: ticks={} hash={} world-seed={} room={} placements={} scatter={}",
                       session.World().GetTick(),
                       session.World().GetReplayHash(),
                       session.Seed.Value,
                       session.World().GetRoom(),
                       session.World().GetPlacements().size(),
                       session.World().GetPlacementDigest());
        return WriteRequestedTrace(traceOutput) == true ? 0 : 1;
    }
#if LUDUS_TARGET_OS == LUDUS_OS_WEB
    (void)cameraMode;
    (void)frameLimit;
    (void)pacingClock;
    gApplication.SetCameraMode(SequenceRequested() == true       ? CameraMode::Sequence
                               : FollowCameraRequested() == true ? CameraMode::Follow
                                                                 : CameraMode::Fixed);
    (void)gApplication.Start();
    emscripten_set_main_loop(Frame, 0, true);
#else
    Application application;
#    if defined(LUDUS_WORLD_NATIVE_AUDIO)
    // No device or mixer storage until Initialize. The owner outlives every frame and Shutdown.
    ludus::audio::AudioSystem audioSystem;
    RoomCues cues(audioSystem, cueOptions);
    ludus::foundation::UniquePtr<GameplayAudio, ludus::foundation::DomainDeleter<GameplayAudio>> gameplayAudio;
    if (gameplayAudioRoot.empty() == false)
    {
        if (ludus::foundation::TryCreateOwned(ludus::foundation::GetSystemAllocationDomain(),
                                              gameplayAudio,
                                              audioSystem) != ludus::foundation::OwnershipStatus::Ok)
        {
            LUDUS_LOG_WARN(logging::LOG_CORE,
                           "Cannot allocate gameplay audio. Free memory and relaunch. Play continues silently.");
        }
        else if (gameplayAudio->Prepare(gameplayAudioRoot, ludus::audio::Mode::Device) == true)
        {
            application.SetGameplayAudio(*gameplayAudio);
        }
    }
    if (cueOptions.Mode != CueMode::Off)
    {
        ludus::audio::SystemConfig deviceConfig;
        deviceConfig.SystemMode = ludus::audio::Mode::Device;
        const bool isVisual = cueOptions.Companion == CueCompanion::VisualOnly;
        if (isVisual == false && audioSystem.Initialize(deviceConfig) != ludus::audio::Status::Ok)
        {
            LUDUS_LOG_ERROR(
                logging::LOG_CORE,
                "Room audio unavailable. Check the output device and relaunch to retry. Movement remains available.");
        }
        else if (cues.Prepare(*levelStorage.Get()) == true)
        {
            [[maybe_unused]] const std::string_view controls =
                cueOptions.Mode == CueMode::Both   ? "Scan with arrows or press L for the room list."
                : cueOptions.Mode == CueMode::Scan ? "Scan with arrows (up north, right east, down south, left west)."
                                                   : "Press L for the room list.";
            LUDUS_LOG_INFO(logging::LOG_CORE,
                           "Room cues {}. {} C repeats from here, X stops, WASD moves, R restarts the packed room.",
                           isVisual == true ? "visual only" : "spoken",
                           controls);
        }
        application.SetRoomCues(cues);
    }
#    endif
    levelStorage = {};
    application.SetSpriteAtlas(spriteAtlas);
    application.SetCameraMode(cameraMode);
    application.SetSpawnDustFixture(spawnDustFixture);
    if (application.SetFrameRateLimit(static_cast<uint32>(frameRateLimit)) == false)
    {
        return 1;
    }
    if (application.Start(ludus::graphics::rhi::BackendSelection::Auto,
                          levelSize != 0 ? levelBytes.GetData() : nullptr,
                          levelSize,
                          isPacingReported) == false)
    {
        return 1;
    }
#    if defined(LUDUS_WORLD_LIVE_GRAPH)
    application.SetLiveGraphDirectory({liveGraphDirectory.data(), liveGraphDirectory.size()});
#    endif
    uint64 presentedFrames = 0;
    for (;;)
    {
        PacingRecord record;
        if (isPacingReported == true)
        {
            record.CpuStart = timing::Now();
        }
        if (application.Frame() == AppState::Stopped || application.GetState() == AppState::Failed)
        {
            break;
        }
        record.HasPresented = application.GetPresentedFrames() != presentedFrames;
        presentedFrames = application.GetPresentedFrames();
        record.IsFinal = frameLimit != 0 && presentedFrames >= frameLimit;
        if (record.IsFinal == false)
        {
            // HR-01 control. Delay the producer once and then for ten consecutive frames.
            // The next frame samples real elapsed time through the unchanged fixed-step driver.
            constexpr uint64 ISOLATED_DELAY = 20;
            constexpr uint64 SLOW_START = 40;
            constexpr uint64 RECOVERY = 50;
            constexpr timing::Duration DELAY = timing::Milliseconds(150);
            if (shouldSlowPacing == true && record.HasPresented == true &&
                (presentedFrames == ISOLATED_DELAY || (presentedFrames >= SLOW_START && presentedFrames < RECOVERY)) &&
                pacingClock.WaitForOrNull(pacingClock.ContextOrNull, DELAY) !=
                    ludus::platform::PacingWaitStatus::Completed)
            {
                LUDUS_LOG_ERROR(ludus::foundation::logging::LOG_CORE,
                                "Pacing slowdown interrupted after frame {}. Repeat the run with --pacing-slowdown.",
                                presentedFrames);
                application.Shutdown();
                return 1;
            }
            record.Pace = application.Pace(pacingClock);
        }
        if (isPacingReported == true)
        {
            application.RecordPacing(pacingReport, record);
        }
        if (record.IsFinal == true)
        {
            break;
        }
    }
    LUDUS_LOG_INFO(ludus::foundation::logging::LOG_CORE,
                   "Reference presented {} frames",
                   application.GetPresentedFrames());
    const AppState state = application.GetState();
    const bool hasStartupReport =
        isStartupReported == false ||
        LogStartupReport(application, levelReadTiming, startupStart, levelSize, startupPackEntry);
    if (traceOutput.empty() == false)
    {
        (void)ludus::foundation::profiling::RecordMemoryGauges();
    }
    application.Shutdown();
#    if defined(LUDUS_WORLD_NATIVE_AUDIO)
    gameplayAudio.Reset();
    if (audioSystem.GetMode() == ludus::audio::Mode::Device)
    {
        (void)audioSystem.BeginShutdown();
    }
#    endif
    const bool isReportWritten = isPacingReported == false || LogPacingReport(pacingReport, shouldTracePacing) == true;
    const bool isTraceWritten = WriteRequestedTrace(traceOutput);
    return state == AppState::Failed || hasStartupReport == false || isTraceWritten == false || isReportWritten == false
               ? 1
               : 0;
#endif
}
