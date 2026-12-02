#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/platform/hosted_capture.h>
#include <ludus/platform/hosted_window.h>

#include <QObject>
#include <QString>

// Editor end of hosted-game capture (graphics debugging G4): the editor asks a game playing in
// the World viewport to capture its own frame over the hosted-window channel. The contract is
// owned by docs/architecture/editor-gui-systems.md, "Hosted capture".

namespace ludus::editor
{
class HostedCaptureSink;

/// @brief Editor end of a hosted game's capture channel.
///
/// PlayViewportSource implements it over its hosted-window endpoint; tests substitute a scripted
/// channel. GUI thread only.
class HostedCaptureTarget
{
public:
    /// True while a game is connected and can answer requests.
    [[nodiscard]] virtual bool IsCaptureConnected() const noexcept = 0;
    /// Send one request to the game's capture bridge; see HostedWindowEndpoint::SendCaptureRequest.
    [[nodiscard]] virtual platform::HostedEndpointStatus
    SendCaptureRequest(const platform::HostedCaptureRequest& request) noexcept = 0;
    /// Operating-system process identifier of the connected game, or zero.
    [[nodiscard]] virtual foundation::uint64 GetCaptureProducerIdentity() const noexcept = 0;
    /// @brief Nonzero identity of the Play session, new for every game window the target accepts.
    ///
    /// A game started again with the same process identifier is still a new session.
    [[nodiscard]] virtual foundation::uint64 GetCaptureSession() const noexcept = 0;
    /// @brief Deliver capture reports, then the channel's end, to `sinkOrNull`.
    ///
    /// Reports are delivered as they are received, before the target reports a disconnection.
    /// Null stops delivery.
    virtual void SetCaptureSink(HostedCaptureSink* sinkOrNull) noexcept = 0;

protected:
    HostedCaptureTarget() noexcept = default;
    ~HostedCaptureTarget() = default;
    HostedCaptureTarget(const HostedCaptureTarget&) = default;
    HostedCaptureTarget& operator=(const HostedCaptureTarget&) = default;
    HostedCaptureTarget(HostedCaptureTarget&&) = default;
    HostedCaptureTarget& operator=(HostedCaptureTarget&&) = default;
};

/// Receives a HostedCaptureTarget's reports on the GUI thread.
class HostedCaptureSink
{
public:
    /// One answer or progress report, in arrival order.
    virtual void AcceptCaptureReport(const platform::HostedCaptureReport& report) noexcept = 0;
    /// @brief The game disconnected or the session stopped; no further reports arrive.
    ///
    /// The target forgets the sink before calling this.
    virtual void EndCaptureChannel() noexcept = 0;

protected:
    HostedCaptureSink() noexcept = default;
    ~HostedCaptureSink() = default;
    HostedCaptureSink(const HostedCaptureSink&) = default;
    HostedCaptureSink& operator=(const HostedCaptureSink&) = default;
    HostedCaptureSink(HostedCaptureSink&&) = default;
    HostedCaptureSink& operator=(HostedCaptureSink&&) = default;
};

/// How a hosted capture ended, or that it has not.
enum class HostedCaptureEnd : foundation::uint8
{
    /// No capture was started, or the active one has not ended.
    None,
    /// The game reported a terminal state (Complete, Failed or Cancelled).
    Reported,
    /// The request could not be sent; nothing reached the game.
    NotSent,
    /// The game disconnected or the Play session stopped before a terminal report.
    ChannelEnded,
    /// A different game or Play session replaced the one the capture was sent to.
    Replaced,
    /// The editor stopped waiting (Abandon()); later reports of the capture are late.
    Abandoned,
};

/// @brief Requests, answers and progress of one editor's captures of a hosted game.
///
/// Owns request numbering and capture identities: identities increase for the editor's
/// lifetime, so a late report of an earlier capture, even from a restarted game, is never
/// taken for the current one. It asks each new Play session what a capture would do (Query)
/// and keeps the answer. A capture stays tied to the session it was sent to: when that session
/// ends or another replaces it, the capture ends with ChannelEnded or Replaced and nothing is
/// sent to the replacement. GUI thread only.
class HostedCaptureClient final : public QObject, public HostedCaptureSink
{
    Q_OBJECT
public:
    /// @param parentOrNull Optional Qt owner.
    explicit HostedCaptureClient(QObject* parentOrNull = nullptr);
    /// Stop receiving reports from the target.
    ~HostedCaptureClient() override;
    HostedCaptureClient(const HostedCaptureClient&) = delete;
    HostedCaptureClient& operator=(const HostedCaptureClient&) = delete;
    HostedCaptureClient(HostedCaptureClient&&) = delete;
    HostedCaptureClient& operator=(HostedCaptureClient&&) = delete;

    /// @brief Follow `targetOrNull`, a game playing in the viewport, or none.
    ///
    /// Call again when the target's connection, process or session changes. A connected
    /// session that has not been asked yet receives a Query. An active capture of another
    /// process or session ends as Replaced, or as ChannelEnded when no game is connected.
    /// @param targetOrNull Borrowed until the next call or destruction.
    void SetTarget(HostedCaptureTarget* targetOrNull);
    /// Process identifier of the connected game; zero without one.
    [[nodiscard]] foundation::uint64 GetProducerIdentity() const noexcept;
    /// Play session of the connected game; zero without one.
    [[nodiscard]] foundation::uint64 GetSession() const noexcept;
    /// True once the current session answered a Query.
    [[nodiscard]] bool HasCapability() const noexcept;
    /// The current session's Query answer; meaningful when HasCapability().
    [[nodiscard]] const platform::HostedCaptureReport& GetCapability() const noexcept;

    /// @brief Ask the connected game to capture its next frame into one request directory.
    /// @param directory Name of a directory the caller created under the game's capture root.
    /// @param deadlineMilliseconds At most platform::MAX_HOSTED_CAPTURE_DEADLINE_MILLISECONDS.
    /// @return Ok when sent; another status, with nothing sent, otherwise.
    [[nodiscard]] platform::HostedEndpointStatus Capture(const platform::HostedCaptureDirectoryName& directory,
                                                         foundation::uint64 deadlineMilliseconds);
    /// Ask the game to cancel the active capture; false when none is active or the request
    /// cannot be sent.
    bool Cancel();
    /// @brief Stop waiting for the active capture, for example after its deadline.
    ///
    /// The capture ends as Abandoned; any later report of it counts as late.
    void Abandon() noexcept;
    /// True while a capture was sent and has not ended.
    [[nodiscard]] bool IsActive() const noexcept;
    /// How the last capture ended; None while it is active or before the first.
    [[nodiscard]] HostedCaptureEnd GetEnd() const noexcept;
    /// The last report of the current or last capture: its answer, then its progress.
    [[nodiscard]] const platform::HostedCaptureReport& GetReport() const noexcept;
    /// True once the game answered the current or last capture request.
    [[nodiscard]] bool IsAnswered() const noexcept;
    /// Process identifier the current or last capture was sent to.
    [[nodiscard]] foundation::uint64 GetCaptureProducerIdentity() const noexcept;
    /// Reports of earlier captures that arrived after the editor moved on; never applied.
    [[nodiscard]] foundation::uint64 GetLateReports() const noexcept;

    void AcceptCaptureReport(const platform::HostedCaptureReport& report) noexcept override;
    void EndCaptureChannel() noexcept override;

Q_SIGNALS:
    /// The target, capability, or the active capture's state changed.
    void Changed();

private:
    void endCapture(HostedCaptureEnd end) noexcept;
    void query();
    HostedCaptureTarget* mTargetOrNull = nullptr;
    foundation::uint64 mProducerIdentity = 0;
    foundation::uint64 mSession = 0;
    bool mIsQueried = false;
    bool mHasCapability = false;
    platform::HostedCaptureReport mCapability{};
    foundation::uint64 mQueryRequest = 0;
    foundation::uint64 mNextRequest = 1;
    foundation::uint64 mCapture = 0;
    foundation::uint64 mCaptureProducerIdentity = 0;
    foundation::uint64 mCaptureSession = 0;
    bool mIsActive = false;
    bool mIsAnswered = false;
    HostedCaptureEnd mEnd = HostedCaptureEnd::None;
    platform::HostedCaptureReport mReport{};
    foundation::uint64 mLateReports = 0;
};
} // namespace ludus::editor
