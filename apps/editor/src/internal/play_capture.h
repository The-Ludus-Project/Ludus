#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QString>
#include <QStringList>

// Play captures of a scripted game: one Play generation's input edges, debugger interactions and
// decisions, as the game's `trace` Script Debug reply returns them, with the package and provider
// identity, the reviewer's stated expectation and a bookmark. tools/behavior-qualification/
// play_capture.py reads and checks the same file.
//
// Thanks to Brian Burg, Richard Bailey, Amy J. Ko and Michael D. Ernst, "Interactive Record/Replay
// for Web Application Debugging", UIST 2013, for replaying recorded inputs to a breakpoint, and to
// Andreas Krämer, Joel Brandt and Jan Borchers, "Using Runtime Traces to Improve Documentation and
// Unit Test Authoring", CHI 2016, for seeding a test from one recorded run.

namespace ludus::editor
{
/// Largest Play capture file the Editor writes or reads.
inline constexpr foundation::int64 MAX_PLAY_CAPTURE_BYTES = 65536;
/// Trace entries the game keeps for one generation (examples/scripted-game/src/play_trace.h).
inline constexpr foundation::int32 MAX_PLAY_TRACE_EVENTS = 48;

/// Outcome of checking a capture against the running package.
enum class PlayCaptureState : foundation::uint8
{
    /// Every input is present and the capture matches the package and provider.
    Complete,
    /// Inputs are missing; Reasons names each and the capture is not evidence until they are supplied.
    Incomplete,
    /// The capture names another package or provider; it requires a fresh capture.
    Mismatch,
};

/// Result of CheckPlayCapture.
struct PlayCaptureCheck
{
    PlayCaptureState State = PlayCaptureState::Incomplete;
    QStringList Reasons;
};

/// Reviewer's statement of a run's outcome, entered before the replay runs.
struct PlayCaptureExpectation
{
    /// Door commands the run applies; negative when not stated.
    foundation::int64 Commands = -1;
    /// Tick of the last command; negative when not stated.
    foundation::int64 Tick = -1;
};

/// Where a bookmark replay stops: before the given 1-based interaction, at a line of the asset's program.
struct PlayCaptureBookmark
{
    foundation::int64 Interaction = 0;
    QString Asset;
    foundation::int64 Line = 0;
};

/// Whether `reply` has the shape of the game's `trace` Script Debug reply.
[[nodiscard]] bool IsPlayTraceReply(const QJsonObject& reply);

/// Fresh presses of the interact action in a trace or capture's events.
[[nodiscard]] foundation::int64 CountPlayInteractions(const QJsonObject& traceOrCapture);

/// @brief Makes a capture from a `trace` reply, the reviewer's expectation and a bookmark.
///
/// An unstated expectation or a bookmark without an interaction and line is stored as null, which
/// CheckPlayCapture reports as missing.
[[nodiscard]] QJsonObject MakePlayCapture(const QJsonObject& trace,
                                          const PlayCaptureExpectation& expectation,
                                          const PlayCaptureBookmark& bookmark);

/// @brief Checks a capture against the package and provider that would replay it.
///
/// Mismatch takes precedence: a capture of another package needs a fresh capture, not repairs.
[[nodiscard]] PlayCaptureCheck
CheckPlayCapture(const QJsonObject& capture, const QString& package, const QString& provider);

/// Reads the bookmark of a capture; zero fields when it has none.
[[nodiscard]] PlayCaptureBookmark GetPlayCaptureBookmark(const QJsonObject& capture);

/// Project-local capture file: `<root>/out/play-captures/play-capture.json`.
[[nodiscard]] QString GetPlayCapturePath(const QString& root);

/// @brief Writes a capture atomically; false, with outMessage set, when it is too large or cannot be written.
[[nodiscard]] bool WritePlayCapture(const QString& path, const QJsonObject& capture, QString& outMessage);

/// @brief Reads a capture of at most MAX_PLAY_CAPTURE_BYTES; false, with outMessage set, otherwise.
///
/// outCapture is left unchanged on failure.
[[nodiscard]] bool ReadPlayCapture(const QString& path, QJsonObject& outCapture, QString& outMessage);
} // namespace ludus::editor
