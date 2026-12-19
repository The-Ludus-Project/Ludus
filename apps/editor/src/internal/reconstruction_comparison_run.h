#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/denoising.hpp>
#include <ludus/graphics/rhi/device.h>

#include "internal/reconstruction_comparison.h"

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Route configuration plus optional history inputs and persistent history state for one replay route.
struct ReconstructionRouteRequest final
{
    ReconstructionRouteSpec Spec;
    const TemporalHistoryInputs* HistoryInputsOrNull = nullptr;
    TemporalHistoryState* HistoryStateOrNull = nullptr;
};

/// Asynchronous runner that replays one immutable FrozenRawBuffer through two reconstruction routes
/// (Route A then Route B) sequentially on the GUI thread without blocking or mutating source bytes.
///
/// Uses Renderer's LinearDenoiser for admitted OIDN RT HDR GPU routes, executes RawPassthrough and
/// TemporalHistory routes directly, isolates failures/unavailability per route so the raw comparison
/// remains available, and computes cross-route comparison when both routes complete.
class ReconstructionComparisonRun final
{
public:
    ~ReconstructionComparisonRun();

    /// Start replaying input through routeA and routeB. Any earlier run is stopped first.
    /// @param device Live RHI device for GPU OIDN routes; may be null when only non-GPU routes run or
    /// when reporting unavailable GPU filters.
    /// @param surface Live RHI surface paired with device.
    /// @param input Immutable frozen raw input buffer; borrowed for Start and copied internally.
    /// @param routeA First route request (spec, optional history inputs and persistent history state).
    /// @param routeB Second route request (spec, optional history inputs and persistent history state).
    /// @param outError Receives why Start was rejected when returning false.
    [[nodiscard]] bool Start(graphics::rhi::DeviceHandle device,
                             graphics::rhi::SurfaceHandle surface,
                             const FrozenRawBuffer& input,
                             const ReconstructionRouteRequest& routeA,
                             const ReconstructionRouteRequest& routeB,
                             QString& outError);

    /// Advance the active route by one non-blocking step.
    void Service();

    /// Cancel any in-flight GPU denoiser work and keep already completed route results inspectable.
    void Stop();

    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] const QString& GetStatus() const noexcept;
    [[nodiscard]] const FrozenRawBuffer& GetFrozenInput() const noexcept;
    [[nodiscard]] const ReconstructionRouteResult& GetRouteA() const noexcept;
    [[nodiscard]] const ReconstructionRouteResult& GetRouteB() const noexcept;
    [[nodiscard]] bool HasCrossRouteComparison() const noexcept;
    [[nodiscard]] const ReferenceComparison& GetCrossRouteComparison() const noexcept;
    [[nodiscard]] const QImage& GetCrossRouteDifference() const noexcept;
    [[nodiscard]] const QJsonObject& GetEnvironmentProvenance() const noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        RouteA,
        RouteB,
        Finished,
    };

    void beginCurrentRoute();
    void finishCurrentRoute();
    void finishRun();
    [[nodiscard]] ReconstructionRouteSpec& currentSpec() noexcept;
    [[nodiscard]] ReconstructionRouteResult& currentResult() noexcept;
    [[nodiscard]] const TemporalHistoryInputs* currentHistoryInputsOrNull() const noexcept;
    [[nodiscard]] TemporalHistoryState* currentHistoryStateOrNull() noexcept;

    graphics::rhi::DeviceHandle mDevice{};
    graphics::rhi::SurfaceHandle mSurface{};
    FrozenRawBuffer mInput;
    ReconstructionRouteSpec mSpecA;
    ReconstructionRouteSpec mSpecB;
    bool mHasHistoryInputsA = false;
    bool mHasHistoryInputsB = false;
    TemporalHistoryInputs mHistoryInputsA;
    TemporalHistoryInputs mHistoryInputsB;
    TemporalHistoryState* mHistoryStateAOrNull = nullptr;
    TemporalHistoryState* mHistoryStateBOrNull = nullptr;
    ReconstructionRouteResult mResultA;
    ReconstructionRouteResult mResultB;
    bool mHasCrossRouteComparison = false;
    ReferenceComparison mCrossRouteComparison{};
    QImage mCrossRouteDifference;
    QJsonObject mEnvironmentProvenance;
    graphics::renderer::LinearDenoiser mDenoiser;
    QString mActiveSourceSha256Before;
    QString mStatus;
    Phase mPhase = Phase::Idle;
    bool mIsWaitingForDenoiser = false;
};
} // namespace ludus::editor
