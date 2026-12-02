#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/network/replication/replication.hpp>

namespace ludus::network
{
/// Maximum unacknowledged inputs that can be resimulated by one predictor.
inline constexpr uint32 MAX_PREDICTION_HISTORY_TICKS = 32;
/// Number of accepted samples retained for one replication slot.
inline constexpr usize MAX_REPLICATION_HISTORY_SAMPLES = 32;
/// Oldest permitted rewind, in server simulation ticks before the current tick.
inline constexpr uint32 MAX_REWIND_AGE_TICKS = MAX_REPLICATION_HISTORY_SAMPLES - 1;

/// Game-owned packed intent for one simulation tick. Serialization and admission belong to the game schema.
using PredictionInput = uint32;

/// Game-defined deterministic transition for local prediction. The same operation runs during
/// replay, so it must avoid game events, external writes and reentry into its predictor.
struct PredictionStep final
{
    const void* ContextOrNull = nullptr; ///< Optional game data, borrowed for the lifetime of the predictor.
    ReplicationState (*SimulateOrNull)(const void* contextOrNull,
                                       uint32 tick,
                                       const ReplicationState& previous,
                                       PredictionInput input) noexcept = nullptr; ///< Return the state after this tick.
};

/// Result of processing an authenticated authoritative checkpoint.
enum class ReconciliationStatus : uint8
{
    Ignored,           ///< Uninitialized, missing transition, zero, duplicate or older acknowledgement.
    Applied,           ///< Accepted authority and replayed all retained inputs after its tick, if any.
    HistoryExpired,    ///< A required input was evicted. Published authority and suspended prediction.
    AwaitingAuthority, ///< Published newer authority while waiting for the submitted tick to be acknowledged.
};

/// Replay cost for one checkpoint. A suspended predictor performs no resimulation.
struct ReconciliationResult final
{
    ReconciliationStatus Status = ReconciliationStatus::Ignored; ///< Outcome and recovery path.
    uint32 ResimulatedTicks = 0;                                 ///< Number of calls to the game transition.
};

/// Allocation-free prediction of one explicitly registered game state on the owner thread.
/// Feed checkpoints only from the authenticated server after the game validates their schema and ownership.
class InputPrediction final
{
public:
    /// Copy the simulation callback. Its optional context remains owned by the caller.
    explicit InputPrediction(PredictionStep step) noexcept;

    /// Start a session/lifetime with an authoritative state after tick. Zero means before the first tick.
    /// Clears recovery and previously submitted inputs. Reset before tick wrap or on ownership change.
    void Reset(uint32 tick, const ReplicationState& state) noexcept;

    /// Simulate and retain one input at the next consecutive nonzero tick. Failure preserves state.
    /// During recovery, keep sending intents through the game input lane while this call returns false.
    [[nodiscard]] bool Predict(uint32 tick, PredictionInput input) noexcept;

    /// Acknowledge all input decisions through tick, including server substitutions for missing input.
    /// State must describe the simulation after that tick. A stale checkpoint preserves all state.
    /// When history expires, the visible state snaps to authority and prediction resumes once
    /// authority reaches the last locally predicted tick. No missing inputs are synthesized in recovery.
    [[nodiscard]] ReconciliationResult Reconcile(uint32 tick, const ReplicationState& state) noexcept;

    /// Return the tick of the currently exposed state, or zero before initialization.
    [[nodiscard]] LUDUS_INLINE uint32 GetStateTick() const noexcept
    {
        return mStateTick;
    }

    /// Return the latest state, predicted when active or authoritative during recovery.
    /// The reference is owned by the predictor and its value changes on the next accepted mutation.
    [[nodiscard]] LUDUS_INLINE const ReplicationState& GetState() const noexcept
    {
        return mState;
    }

    /// Return the last authoritative input decision tick, or zero before initialization.
    [[nodiscard]] LUDUS_INLINE uint32 GetAcknowledgedTick() const noexcept
    {
        return mAcknowledgedTick;
    }

private:
    PredictionStep mStep;
    ReplicationState mState{};
    StaticArray<PredictionInput, MAX_PREDICTION_HISTORY_TICKS> mInputs{};
    uint32 mAcknowledgedTick = 0;
    uint32 mSubmittedTick = 0;
    uint32 mStateTick = 0;
    bool mHasBaseline = false;
};

/// Relationship of a requested playout tick to the retained samples.
enum class PresentationStatus : uint8
{
    Unavailable,   ///< Empty history or invalid time. Output is preserved.
    BeforeHistory, ///< Requested time precedes the oldest sample. Hold the oldest sample.
    Exact,         ///< Requested time has an exact authoritative sample.
    Interpolated,  ///< Two samples bracket the request. The game applies the blend to continuous fields.
    Underflow,     ///< Requested time is newer than the latest sample. Hold the newest sample.
};

/// Samples and blend for game-owned interpolation. Discrete fields remain the game's decision.
struct ReplicationPresentation final
{
    ReplicationSample Earlier; ///< State at the start of the interval, or the held sample.
    ReplicationSample Later;   ///< State at the end of the interval, identical to Earlier for a hold or exact match.
    foundation::float64 Fraction = 0; ///< Fraction of the earlier-to-later tick interval, in [0, 1].
};

/// Bounded history for one replication slot, owned by the game on its tick thread.
/// Use separate instances for client presentation and trusted server rewind.
class ReplicationHistory final
{
public:
    /// Clear on session replacement, disappearance, or an authored discontinuity such as a teleport.
    void Reset() noexcept;

    /// Copy a newer sample for this slot. Reject zero identities/ticks, duplicates and older data.
    /// A newer generation or relevance view starts a new interval. Failure preserves history.
    /// Clients feed only accepted ReplicationClient samples. Servers record their own tick states.
    [[nodiscard]] bool Record(const ReplicationSample& sample) noexcept;

    /// Read a bracket at a fractional server tick chosen by the caller's presentation clock and delay.
    /// The returned pair never crosses a lifetime or relevance boundary. Underflow holds with zero
    /// extrapolation. Unavailable preserves outPresentation.
    [[nodiscard]] PresentationStatus ReadPresentation(foundation::float64 requestedTick,
                                                      ReplicationPresentation& outPresentation) const noexcept;

    /// Read an exact tick from server-owned history without changing the live simulation.
    /// The server supplies the current tick, age policy and authenticated eligibility verdict.
    /// Reject a future tick, a different lifetime, an absent sample or an over-age request.
    /// The engine caps age at MAX_REWIND_AGE_TICKS. Failure preserves outSample.
    [[nodiscard]] bool ReadRewind(ReplicationId id,
                                  uint32 serverTick,
                                  uint32 requestedTick,
                                  uint32 maxAgeTicks,
                                  bool isEligible,
                                  ReplicationSample& outSample) const noexcept;

private:
    [[nodiscard]] const ReplicationSample& readNewest(usize offset) const noexcept;

    StaticArray<ReplicationSample, MAX_REPLICATION_HISTORY_SAMPLES> mSamples{};
    usize mNext = 0;
    usize mCount = 0;
};
} // namespace ludus::network
