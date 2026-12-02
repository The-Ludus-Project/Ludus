#pragma once

// -----------------------------------------------------------------------------
// Trace lifecycle & capture control (final design §15, §21, §22).
//
// This is the NON-ubiquitous control surface: the platform/app layer calls it to
// arm a capture, register threads, and export. Ordinary code never includes it;
// it only uses the macros in profiling.hpp. Kept off the hot path, so it may use
// slightly heavier facilities than the instrumentation header (still no
// exceptions, still no iostreams).
// -----------------------------------------------------------------------------

#include <ludus/foundation/base/types.h>

#include <string_view>

namespace ludus::foundation::profiling
{

/// Recorder health (§21). Active recording counts are best-effort snapshots.
struct TraceHealth
{
    uint64 EventsRecorded = 0;            ///< Events accepted since arming, including events later evicted.
    uint64 EventsDropped = 0;             ///< over-capacity drops during capture
    uint64 ThreadsRegistered = 0;         ///< Thread-name entries registered since process startup.
    uint64 EventsEvicted = 0;             ///< Accepted events overwritten by rolling retention.
    uint64 EvictedThroughNanoseconds = 0; ///< Latest evicted timestamp, valid when EventsEvicted is nonzero.
    usize ReservedBytes = 0; ///< Recorder chunk slab bytes, excluding export scratch and registration tables.
};

/// @brief Register the calling thread with the tracer so its events are attributed and its partial chunk is flushed
/// on exit.
///
/// Assigns a stable profiling-local thread id and records the human-readable name for export. Safe to call before
/// BeginCapture. Idempotent per thread. (Profiling keeps its own thread identity rather than depending on the
/// logging module, preserving the FoundationBase-only dependency direction — AGENTS.md.)
void RegisterThreadForTrace(std::string_view threadName) noexcept;

/// @brief Unregister the calling thread (publishes its partial chunk).
///
/// Optional — thread destruction does this automatically.
void UnregisterThreadForTrace() noexcept;

/// Default size of the CPU recorder slab, in chunks.
inline constexpr usize DEFAULT_TRACE_CHUNKS = 64;

/// @brief Arm a capture session.
///
/// Reserves one slab of `maxChunks` 64-byte-aligned chunks (about 96 KiB each; zero is treated as one) so recording
/// never allocates. Events of a previous capture that were not exported are discarded.
/// @param maxChunks Bound on total trace memory, in chunks.
/// @return False when a capture is already active, the slab size overflows `usize`, or the reservation fails; tracing
/// then stays disabled and the engine runs normally (§21).
/// @note Capture control calls (Begin/End/Export) must be serialized by the caller. Producer threads may keep
/// emitting events across them.
bool BeginCapture(usize maxChunks = DEFAULT_TRACE_CHUNKS) noexcept;

/// Fixed-budget policy for an opt-in rolling CPU capture.
struct HitchCaptureOptions
{
    usize MaxChunks =
        DEFAULT_TRACE_CHUNKS;          ///< Maximum number of chunks in the existing recorder slab; must be positive.
    uint64 FrameBudgetNanoseconds = 0; ///< Trigger on the first interval strictly above this positive budget.
    uint64 PreTriggerFrames = 0;       ///< Complete intervals requested before the triggering interval.
    uint64 PostTriggerFrames = 0;      ///< Intervals to record after the triggering interval before sealing.
};

/// Result of supplying a boundary to the hitch capture controller.
enum class HitchFrameResult : uint8
{
    Inactive,        ///< No active hitch capture.
    InvalidBoundary, ///< ID or timestamp is out of order; the boundary was ignored.
    Armed,           ///< Recording and waiting for an over-budget interval.
    Triggered,       ///< First over-budget interval identified; collecting the requested post-trigger frames.
    Complete,        ///< Capture sealed and available for export; recorder health may still report missing coverage.
};

/// Begin a bounded rolling CPU capture. Reclaims the oldest published chunks as necessary.
/// Returns false on invalid options, disabled profiling, an active capture, or allocation failure.
/// Serialize all capture controls, including RecordHitchFrame, with Begin/End and export.
[[nodiscard]] bool BeginHitchCapture(const HitchCaptureOptions& options) noexcept;

/// Supply a frame boundary and record a numbered FrameMark on the calling thread.
/// Call from the same controller thread with positive consecutive IDs and nondecreasing timestamps. Use NowTicks()
/// for live capture. A frame-marker-only replay may supply a scripted monotonic timeline, which must use the same
/// clock domain as every event in that capture. The first boundary seeds the comparison. Later IDs identify the
/// interval ending at that boundary. Complete seals the trace. Export after leaving the frame loop.
/// EndCapture can stop an unfinished window early. Export reports the available interval and trigger status.
[[nodiscard]] HitchFrameResult RecordHitchFrame(uint64 frameId, uint64 boundaryNanoseconds) noexcept;

/// @brief End the active capture session and join its producers.
///
/// Disarms recording, waits for threads that are writing an event, and publishes every thread's partial chunk, so
/// all retained events are available to ExportPerfettoTrace(), including those of threads that are still running. Safe
/// to call when no capture is active.
/// @note Waits only for an in-progress event write; a producer thread suspended in the middle of one delays the return.
void EndCapture() noexcept;

/// Whether a stopped CPU recording still has published events awaiting serialization/export.
/// Does not drain or discard data. Serialize this control query with Begin/End/Export;
/// active producers may still hold unpublished events, so this is not an active-capture test.
[[nodiscard]] bool HasUnexportedTrace() noexcept;

/// @brief Serialise the most recent capture to a Chrome/Perfetto trace-event JSON file (final design §16 primary
/// viewer path).
///
/// Off the hot path. Returns false on I/O failure or when nothing was captured. Safe no-op in a disabled build.
/// On web this writes the Emscripten virtual filesystem (normally in-memory
/// MEMFS), not a persistent host file. The application must explicitly download
/// the bytes before page teardown; see tools/web-observability-probe/shell.html.
bool ExportPerfettoTrace(std::string_view path) noexcept;

/// Read the reserved slab size and capture health without draining any events.
[[nodiscard]] TraceHealth GetTraceHealth() noexcept;

} // namespace ludus::foundation::profiling
