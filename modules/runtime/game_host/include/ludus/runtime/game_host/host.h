#pragma once

// Ludus::GameHost public surface (project-live-reload design 1/2).
//
// The GameHost is a Qt-free static runtime library that owns the engine
// lifecycles, the game window, the RHI session and ONE play session. It loads a
// project's native gameplay module (or, in a shipping build, dispatches to a
// statically linked implementation of the same game). The editor never links
// this; it supervises a host executable over the local play protocol.
//
// This header exposes only the host's run loop entry and configuration. The ABI
// identity, module loader, reload transaction and property plumbing are private
// implementation (src/internal). Public headers use Ludus aliases, explicit
// includes, no private/heavy headers and non-template boundaries (design 2).

#include <ludus/foundation/base/types.h>
#include <ludus/runtime/game_api/api.h>

#include <string_view>

namespace ludus::runtime::game_host
{
using ludus::foundation::int32;
using ludus::foundation::uint32;
using ludus::foundation::uint64;

/// @brief How the host obtains the gameplay implementation.
///
/// The same native session loop drives both sources. The dynamic source loads an immutable module generation
/// by path and can use the editor control protocol. The static source links a gameplay implementation into
/// the player executable.
// NOLINTNEXTLINE(performance-enum-size)
enum class GameplaySource : uint32
{
    // Load a native module generation from an absolute canonical path (dev).
    DynamicModule = 0,
    // Dispatch to the statically linked LudusGetGameApi in this executable.
    Static = 1
};

/// @brief How the host presents frames.
///
/// A real windowed session drives the platform window + RHI; a headless session runs the full lifecycle without a
/// surface so loader/reload/property behavior is testable where no GPU/display exists. A headless session is NOT
/// proof of rendered-window behavior (requirement L15).
// NOLINTNEXTLINE(performance-enum-size)
enum class Presentation : uint32
{
    Windowed = 0,
    Headless = 1
};

/// @brief Terminal reason a host run loop ended.
///
/// Distinct from any module-returned status: a crash/hang is handled by the supervisor, not reported here.
// NOLINTNEXTLINE(performance-enum-size)
enum class RunResult : int32
{
    Ok = 0,
    BadArguments = 1,
    ModuleLoadFailed = 2,
    IncompatibleModule = 3,
    WindowUnavailable = 4,
    RenderingUnavailable = 5,
    ProtocolError = 6,
    Internal = 7
};

/// Optional structural publication on the host thread after each advanced simulation tick.
/// Host-owned code and context must outlive Run. Never register a reloadable module address.
/// A paused frame, failed update or interrupted script does not publish. A resumed tick publishes once.
struct WorldCommit final
{
    /// Return true to continue (including pending loads), false to terminate a failed session.
    bool (*RunOrNull)(void*) noexcept = nullptr;
    /// Borrowed state passed to RunOrNull. The callback may not reenter the session.
    void* ContextOrNull = nullptr;
};

/// @brief Static configuration for one host run. argv/cwd compatibility with the v1
/// executable Run is preserved by the host executable's main (design 3).
struct HostConfig final
{
    GameplaySource Source = GameplaySource::DynamicModule;
    Presentation Mode = Presentation::Windowed;

    /// @brief Absolute canonical path inside a leased generation directory.
    ///
    /// UTF-8; drive-absolute (`C:\...`) on Windows. Each generation is a distinct file, since Windows locks a loaded
    /// DLL. Used only for DynamicModule. Empty for Static.
    std::string_view ModulePath;

    /// @brief Protocol stream socket inherited from the supervisor, or -1 to run without a
    /// control channel (legacy Run / local smoke). A Unix-domain socket descriptor on Linux and
    /// macOS; on Windows, the numeric value of an inherited Winsock SOCKET handle of a connected
    /// stream pair. The host makes it nonblocking and never closes it.
    int32 ControlFd = -1;

    /// Project/game identity passed through to the module's Create.
    uint64 ProjectId = 0;
    uint64 GameId = 0;
    uint64 ProjectEpoch = 1;
    uint64 InitialGeneration = 1;
    game_api::ByteView AuthoredDocument;
    /// @brief Complete Editor-prepared `.luplay` file the session draws through Engine Raster.
    ///
    /// Borrowed for the duration of Run or RunStatic. GameHost decodes it before the module's Create and resolves
    /// the logical resource keys of a WorldFrame module's snapshots against it. Empty runs without prepared
    /// content. An unreadable file or one prepared for another renderer returns BadArguments before Create; a
    /// windowed session on a build without Engine Raster World presentation returns RenderingUnavailable.
    game_api::ByteView PreparedWorld;
    bool AwaitLoad = false; ///< Editor startup: Hello precedes any gameplay Create.

    /// @brief Maximum completed Update calls for a dynamic session or loop iterations for a static session.
    ///
    /// Zero leaves the run unbounded. A static run counts iterations while a script pause retains the last
    /// completed render, so a bounded headless run can still terminate.
    uint64 MaxFrames = 0;
    WorldCommit Commit{}; ///< Optional project-owned World publication shared by live and static sessions.
};

/// @brief Run one host session to completion.
///
/// Owns engine init/shutdown, window + RHI (for Windowed), the gameplay module lifecycle and, when a ControlFd is
/// set, the play protocol loop.
[[nodiscard]] RunResult Run(const HostConfig& config) noexcept;

/// @brief Entry signature of a statically linked gameplay implementation.
///
/// A shipping build passes its in-process LudusGetGameApi to the same native session loop used by hosted Play.
using StaticEntryFn = game_api::GetGameApiFn;

/// @brief Shared executable entry.
///
/// Native argv/cwd remain owned by the process. A static entry selects standalone playback and shares the
/// native frame timing, presentation and retirement policies.
[[nodiscard]] int32 RunMain(int32 argc, const char* const* argv, StaticEntryFn entry = nullptr) noexcept;

/// Run a project host with a structural World owner. Arguments and dispatch follow RunMain.
/// The callback never runs during module inspection. Keep its state alive through return.
[[nodiscard]] int32
RunWorldMain(int32 argc, const char* const* argv, WorldCommit commit, StaticEntryFn entryOrNull = nullptr) noexcept;

/// @brief Run one host session against a statically linked gameplay implementation.
///
/// Pass the project's LudusGetGameApi as entry. Static dispatch supports standalone operation only.
/// A control channel or AwaitLoad request returns ProtocolError before invoking entry.
/// A supported ScriptPaused result retains the last render and suspends updates until exit.
/// Window close or MaxFrames ends a retained session, retiring the instance before return.
[[nodiscard]] RunResult RunStatic(const HostConfig& config, StaticEntryFn entry) noexcept;

/// @brief Explicit metadata probe in a separate host process; validates the ABI and
/// SDK identity without creating an instance or starting a graphics session.
/// Returns ModuleLoadFailed for a missing or unloadable module and IncompatibleModule for a rejected one; metadata
/// is written only on Ok.
[[nodiscard]] RunResult InspectModule(std::string_view path, game_api::GameMetadata& metadata) noexcept;

/// @brief The host's own ABI identity string (the compatibility key it stamps and compares against a module's
/// embedded identity).
///
/// Exposed for the host executable to report in Hello and for acceptance tooling.
[[nodiscard]] std::string_view HostIdentity() noexcept;

// The host's gameplay ABI major/minor.
[[nodiscard]] uint32 HostAbiMajor() noexcept;
[[nodiscard]] uint32 HostAbiMinor() noexcept;
} // namespace ludus::runtime::game_host
