#pragma once

// RV4 author-facing contract for project C++ render callbacks. The generated view of each callback
// includes this header. The workflow is in
// docs/development/render-graph-authoring.md#write-a-render-callback-in-c.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/strings/static_string.hpp>

#include <ludus/runtime/render_variables/schedule.hpp>

#include <string_view>

namespace ludus::runtime::render_callbacks
{
using foundation::BorrowedView;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Longest status or trace message in bytes. Longer text is cut.
inline constexpr usize MAX_MESSAGE_BYTES = 240;
/// Longest source path in bytes carried with a status or trace record.
inline constexpr usize MAX_SOURCE_PATH_BYTES = 1024;
/// Trace records one evaluation can report. Later records are counted as dropped.
inline constexpr uint32 MAX_TRACE_RECORDS = 64;

/// Bounded UTF-8 message.
using MessageText = foundation::StaticString<MAX_MESSAGE_BYTES>;
/// Bounded source path as the compiler spelled it.
using SourcePath = foundation::StaticString<MAX_SOURCE_PATH_BYTES>;

/// Structured result category of one evaluation.
enum class Outcome : uint8
{
    /// Publish every output together.
    Ready,
    /// An input value cannot be used. Correct the named input.
    InvalidInput,
    /// The method did not converge or lacks samples. Refine it and run again.
    Unresolved,
    /// Any other failure.
    Failed,
};

/// Number of Outcome values.
inline constexpr usize OUTCOME_COUNT = 4;

/// Why and where an evaluation ended. A status other than Ready publishes no output.
struct Status final
{
    /// Result category.
    Outcome Code = Outcome::Ready;
    /// One sentence for the author, empty on success.
    MessageText Message;
    /// Source file that produced a failure, empty on success.
    SourcePath File;
    /// One-based source line, zero when unknown.
    uint32 Line = 0;
};

/// Finish an evaluation and publish its outputs.
[[nodiscard]] Status Succeed() noexcept;

/// End an evaluation without publishing. The editor opens the calling line.
/// @param code Category other than Ready. Ready is reported as Failed.
/// @param message One sentence naming the cause and the repair, cut at MAX_MESSAGE_BYTES.
/// @param file Leave at the default to record the caller.
/// @param line Leave at the default to record the caller.
[[nodiscard]] Status Fail(Outcome code,
                          std::string_view message,
                          const char* file = __builtin_FILE(),
                          uint32 line = static_cast<uint32>(__builtin_LINE())) noexcept;

/// Value-only description of the current evaluation, never a device or gameplay object.
struct Event final
{
    /// Why the schedule asked for this evaluation.
    variables::Reason Why = variables::Reason::FirstUse;
    /// Nonzero identity, increasing within one session.
    uint64 Run = 0;
    /// Presentation serial, zero before the first one.
    uint64 Frame = 0;
    /// View identity for render and completion events, otherwise zero.
    uint64 View = 0;
    /// Render serial for render and completion events, otherwise zero.
    uint64 Render = 0;
};

/// One reported diagnostic.
struct TraceRecord final
{
    /// Author's label or message.
    MessageText Label;
    /// Reported number when HasValue is true.
    float64 Value = 0;
    /// Whether Value was supplied.
    bool HasValue = false;
    /// Source file of the report.
    SourcePath File;
    /// One-based source line of the report.
    uint32 Line = 0;
};

/// Receives records in report order on the evaluating thread. The owner outlives the evaluation.
class TraceSink
{
public:
    /// Accept one bounded record. The reference is valid only during the call.
    virtual void Write(const TraceRecord& record) noexcept = 0;

protected:
    /// Destroyed by its owner, never through this interface.
    ~TraceSink() = default;
};

/// Diagnostic writer for one evaluation. Records leave the worker at once, so the last one before a
/// crash is kept. A trace never publishes a value or wakes another operation.
class Trace final
{
public:
    /// Report through an owner's sink for one evaluation.
    explicit Trace(TraceSink& inoutSink) noexcept;
    /// Discard every record without formatting it, as a shipping player does.
    Trace() noexcept = default;
    /// A writer belongs to one evaluation.
    Trace(const Trace&) = delete;
    /// A writer cannot be rebound.
    Trace& operator=(const Trace&) = delete;

    /// Report a labelled number. Nonfinite values are kept, so a trace can show them.
    void Report(std::string_view label,
                float64 value,
                const char* file = __builtin_FILE(),
                uint32 line = static_cast<uint32>(__builtin_LINE())) noexcept;
    /// Report a sentence.
    void Print(std::string_view message,
               const char* file = __builtin_FILE(),
               uint32 line = static_cast<uint32>(__builtin_LINE())) noexcept;
    /// Records beyond MAX_TRACE_RECORDS in this evaluation.
    [[nodiscard]] LUDUS_INLINE uint32 GetDroppedCount() const noexcept
    {
        return mDropped;
    }

private:
    void write(const TraceRecord& record) noexcept;

    TraceSink* mSinkOrNull = nullptr;
    uint32 mCount = 0;
    uint32 mDropped = 0;
};
} // namespace ludus::runtime::render_callbacks
