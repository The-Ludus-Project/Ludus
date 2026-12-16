#pragma once

// Runs the reviewed door fixture through one replay driver: an isolated provider
// with a cooked candidate package, or the packaged player's game API. The fixture
// owns every expectation; drivers only report what an Update produced.
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <cstdio>
#include <cstring>

#include "door_fixture.h"

namespace ludus::s7::door
{
/// @brief One replay target. Every callback receives User and returns false only when the target failed.
///
/// A divergence from the fixture is not a failure of the target; the runner records it.
struct Driver
{
    void* User;
    /// Starts a fresh generation at the fixture's initial state.
    bool (*Begin)(void* user) noexcept;
    /// Captures a checkpoint of the current generation.
    bool (*Save)(void* user) noexcept;
    /// Replaces the current generation with a fresh one restored from the last checkpoint.
    bool (*Restore)(void* user) noexcept;
    /// Delivers one Update with the given HeldActions and reports its result.
    bool (*Step)(void* user, foundation::uint32 heldActions, Observation& outObservation) noexcept;
};

/// First difference between the fixture and a replay.
struct Divergence
{
    /// One-based tick of the first difference, counted from the start of the run; 0 when the run matched.
    foundation::uint32 Tick = 0;
    Event Input = Event::Idle;
    Observation Expected;
    Observation Observed;
};

/// Matrix input sequence after the checkpoint.
struct Sequence
{
    foundation::StaticArray<Event, MATRIX_MAX_EVENTS> Events = {};
    foundation::usize Length = 0;
};

/// Result of the bounded input matrix.
struct MatrixResult
{
    /// Whether the checkpoint matched the reviewed state; the matrix runs only from that state.
    bool IsSeeded = false;
    /// Valid sequences replayed.
    foundation::uint32 Sequences = 0;
    /// Sequences with any difference from the fixture.
    foundation::uint32 Failures = 0;
    /// First failing sequence in length, then event, order: the shortest failing input.
    Sequence Shortest;
    Divergence ShortestDivergence;
};

/// Every fixture replay of one target.
struct Report
{
    foundation::uint32 Threshold = 0;
    /// Uninterrupted journey from the initial state.
    Divergence Journey;
    /// Journey saved after CHECKPOINT_ROWS and finished in a restored generation.
    Divergence Restored;
    MatrixResult Matrix;

    [[nodiscard]] bool HasPassed() const noexcept
    {
        return Journey.Tick == 0 && Restored.Tick == 0 && Matrix.IsSeeded == true && Matrix.Failures == 0 &&
               Matrix.Sequences != 0;
    }
};

/// @brief Replays journey rows [firstRow, endRow), recording the first difference in inoutDivergence.
/// @return false when the target failed or the fixture row is impossible.
[[nodiscard]] inline bool ReplayJourney(const Driver& driver,
                                        foundation::uint32 threshold,
                                        foundation::usize firstRow,
                                        foundation::usize endRow,
                                        HostKey& inoutKey,
                                        Divergence& inoutDivergence) noexcept
{
    for (foundation::usize row = firstRow; row < endRow; ++row)
    {
        const JourneyRow& step = JOURNEY[row];
        Observation observed;
        if (TryApplyEvent(step.Input, inoutKey) == false ||
            driver.Step(driver.User, GetHeldActions(inoutKey), observed) == false)
        {
            return false;
        }
        const Observation expected = GetExpectedObservation(step, threshold);
        if (inoutDivergence.Tick == 0 && AreObservationsEqual(expected, observed) == false)
        {
            inoutDivergence =
            {
                .Tick = static_cast<foundation::uint32>(row + 1),
                .Input = step.Input,
                .Expected = expected,
                .Observed = observed,
            };
        }
    }
    return true;
}

/// @brief Decodes matrix index `index` of the given length, first event most significant.
/// @return false when the sequence is impossible from a released key.
[[nodiscard]] constexpr bool
TryMakeSequence(foundation::usize length, foundation::usize index, Sequence& outSequence) noexcept
{
    outSequence = {};
    outSequence.Length = length;
    foundation::usize remainder = index;
    for (foundation::usize i = length; i > 0; --i)
    {
        outSequence.Events[i - 1] = static_cast<Event>(remainder % EVENT_COUNT);
        remainder /= EVENT_COUNT;
    }
    HostKey key;
    for (foundation::usize i = 0; i < length; ++i)
    {
        if (TryApplyEvent(outSequence.Events[i], key) == false)
        {
            return false;
        }
    }
    return true;
}

/// @brief Replays every valid sequence of up to MATRIX_MAX_EVENTS events, each in a generation restored from the
/// last checkpoint.
/// @pre The driver holds the reviewed checkpoint taken after CHECKPOINT_ROWS journey rows.
[[nodiscard]] inline bool
RunMatrix(const Driver& driver, foundation::uint32 threshold, MatrixResult& outResult) noexcept
{
    outResult = {};
    outResult.IsSeeded = true;
    foundation::usize combinations = 1;
    for (foundation::usize length = 1; length <= MATRIX_MAX_EVENTS; ++length)
    {
        combinations *= EVENT_COUNT;
        for (foundation::usize index = 0; index < combinations; ++index)
        {
            Sequence sequence;
            if (TryMakeSequence(length, index, sequence) == false)
            {
                continue;
            }
            if (driver.Restore(driver.User) == false)
            {
                return false;
            }
            HostKey key;
            foundation::uint32 freshInteractions = 0;
            Divergence divergence;
            for (foundation::usize i = 0; i < length; ++i)
            {
                const Event event = sequence.Events[i];
                (void)TryApplyEvent(event, key);
                freshInteractions += IsDeclaredFreshInteraction(event) == true ? 1 : 0;
                Observation observed;
                if (driver.Step(driver.User, GetHeldActions(key), observed) == false)
                {
                    return false;
                }
                const Observation expected = GetExpectedMatrixObservation(freshInteractions, threshold);
                if (divergence.Tick == 0 && AreObservationsEqual(expected, observed) == false)
                {
                    divergence =
                    {
                        .Tick = static_cast<foundation::uint32>(i + 1),
                        .Input = event,
                        .Expected = expected,
                        .Observed = observed,
                    };
                }
            }
            ++outResult.Sequences;
            if (divergence.Tick != 0)
            {
                if (outResult.Failures == 0)
                {
                    outResult.Shortest = sequence;
                    outResult.ShortestDivergence = divergence;
                }
                ++outResult.Failures;
            }
        }
    }
    return true;
}

/// @brief Runs the uninterrupted journey, the checkpointed journey and the input matrix.
///
/// The matrix is seeded only when the target reached the reviewed checkpoint state; otherwise the report marks it
/// unseeded and the journey divergence names the cause.
/// @return false when the target failed; a passed or diverged replay returns true with outReport filled.
[[nodiscard]] inline bool RunReplays(const Driver& driver, foundation::uint32 threshold, Report& outReport) noexcept
{
    outReport = {};
    outReport.Threshold = threshold;
    if (IsSupportedThreshold(threshold) == false)
    {
        return false;
    }
    HostKey key;
    if (driver.Begin(driver.User) == false ||
        ReplayJourney(driver, threshold, 0, JOURNEY_TICKS, key, outReport.Journey) == false)
    {
        return false;
    }
    key = {};
    if (driver.Begin(driver.User) == false ||
        ReplayJourney(driver, threshold, 0, CHECKPOINT_ROWS, key, outReport.Restored) == false)
    {
        return false;
    }
    const bool isCheckpointReviewed = outReport.Restored.Tick == 0;
    if (driver.Save(driver.User) == false || driver.Restore(driver.User) == false ||
        ReplayJourney(driver, threshold, CHECKPOINT_ROWS, JOURNEY_TICKS, key, outReport.Restored) == false)
    {
        return false;
    }
    return isCheckpointReviewed == false || RunMatrix(driver, threshold, outReport.Matrix);
}

/// Writes text to stdout; report writing never fails a replay.
inline void WriteText(const char* text) noexcept
{
    (void)std::fwrite(text, 1, std::strlen(text), stdout);
}

inline void WriteNumber(foundation::uint64 value) noexcept
{
    constexpr foundation::usize MAX_DIGITS = 20;
    constexpr foundation::uint64 DECIMAL_BASE = 10;
    foundation::StaticArray<char, MAX_DIGITS> digits = {};
    foundation::usize offset = MAX_DIGITS;
    do
    {
        digits[--offset] = static_cast<char>('0' + value % DECIMAL_BASE);
        value /= DECIMAL_BASE;
    } while (value != 0);
    (void)std::fwrite(digits.GetData() + offset, 1, MAX_DIGITS - offset, stdout);
}

inline void WriteObservation(const Observation& observation) noexcept
{
    WriteText("{\"interactions\":");
    WriteNumber(observation.Interactions);
    WriteText(",\"commands\":");
    WriteNumber(observation.Commands);
    WriteText(",\"door_open\":");
    WriteText(observation.IsDoorOpen == true ? "true" : "false");
    WriteText("}");
}

inline void WriteDivergence(const Divergence& divergence) noexcept
{
    WriteText("{\"first_divergent_tick\":");
    WriteNumber(divergence.Tick);
    if (divergence.Tick != 0)
    {
        WriteText(",\"input\":\"");
        WriteText(GetEventName(divergence.Input));
        WriteText("\",\"expected\":");
        WriteObservation(divergence.Expected);
        WriteText(",\"observed\":");
        WriteObservation(divergence.Observed);
    }
    WriteText("}");
}

/// @brief Writes the report as one JSON object; docs/architecture/behavior-s7.md#door-replay-fixture names its fields.
inline void WriteReport(const Report& report) noexcept
{
    WriteText("{\"threshold\":");
    WriteNumber(report.Threshold);
    WriteText(",\"journey_ticks\":");
    WriteNumber(JOURNEY_TICKS);
    WriteText(",\"checkpoint_tick\":");
    WriteNumber(CHECKPOINT_ROWS);
    WriteText(",\"journey\":");
    WriteDivergence(report.Journey);
    WriteText(",\"restored\":");
    WriteDivergence(report.Restored);
    WriteText(",\"matrix\":{\"seeded\":");
    WriteText(report.Matrix.IsSeeded == true ? "true" : "false");
    WriteText(",\"max_events\":");
    WriteNumber(MATRIX_MAX_EVENTS);
    WriteText(",\"sequences\":");
    WriteNumber(report.Matrix.Sequences);
    WriteText(",\"failures\":");
    WriteNumber(report.Matrix.Failures);
    WriteText(",\"shortest\":[");
    for (foundation::usize i = 0; i < report.Matrix.Shortest.Length; ++i)
    {
        WriteText(i == 0 ? "\"" : ",\"");
        WriteText(GetEventName(report.Matrix.Shortest.Events[i]));
        WriteText("\"");
    }
    WriteText("],\"divergence\":");
    WriteDivergence(report.Matrix.ShortestDivergence);
    WriteText("},\"passed\":");
    WriteText(report.HasPassed() == true ? "true" : "false");
    WriteText("}");
}
} // namespace ludus::s7::door
