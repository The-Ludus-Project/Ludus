#pragma once

// Runs the reviewed door fixture through one replay driver: an isolated provider
// with a cooked candidate package, or the packaged player's game API. The fixture
// owns every expectation; drivers only report what an Update produced.
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/behavior/behavior.h>

#include <cstdio>
#include <cstring>

#include "door_fixture.h"

namespace ludus::s7::door
{
/// @brief Returns the contract's door request operation, `RequestDoorOpen`, or nullptr when it has none.
[[nodiscard]] inline const runtime::behavior::Operation*
FindDoorOperationOrNull(const runtime::behavior::Contract& contract) noexcept
{
    for (const runtime::behavior::Operation& operation : contract.Operations)
    {
        if (std::strcmp(operation.Name, "RequestDoorOpen") == 0)
        {
            return &operation;
        }
    }
    return nullptr;
}

/// Door request evidence a target recorded for one tick.
enum class RequestEvidence : foundation::uint8
{
    Unrecorded, ///< The target records no request evidence.
    None,       ///< The rule did not run, or ran without requesting the door.
    Requested,  ///< The rule requested the door; RequestStatus holds the receiver's admission status.
};

/// What one Update produced and what the target recorded about it.
struct TickRecord
{
    Observation Observed;
    /// Whether the provider ran the rule on this tick.
    bool IsEvaluated = false;
    RequestEvidence Request = RequestEvidence::Unrecorded;
    runtime::behavior::CommandStatus RequestStatus = runtime::behavior::CommandStatus::Accepted;
    /// Execution identity of the active generation.
    foundation::uint64 Execution = 0;
};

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
    /// Delivers one Update with the given HeldActions under the host conditions and records its result.
    bool (*Step)(void* user,
                 foundation::uint32 heldActions,
                 const Conditions& conditions,
                 TickRecord& outRecord) noexcept;
    /// Whether Step records the rule's door request and its admission status.
    bool HasRequestEvidence;
    /// Whether Step can apply Conditions::IsDoorLocked.
    bool CanLockDoor;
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

/// Admission status of the door request while the door of WhyCase::Rejected is locked.
inline constexpr runtime::behavior::CommandStatus REJECTED_STATUS = runtime::behavior::CommandStatus::MissingCapability;

/// Explanation of one why-case replay.
struct WhyResult
{
    /// False when the target cannot apply the case's host conditions.
    bool IsRun = false;
    WhyAnswer Answer;
    /// Admission status when the nearest decision is Rejected.
    runtime::behavior::CommandStatus RejectionStatus = runtime::behavior::CommandStatus::Accepted;
    /// Execution identity of the generation that ran the case.
    foundation::uint64 Execution = 0;
    /// Whether the answer matches the reviewed one, reduced to the target's evidence.
    bool IsConsistent = false;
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
    /// Whether the why-case evidence includes the rule's door requests.
    bool HasRequestEvidence = false;
    foundation::StaticArray<WhyResult, WHY_CASE_COUNT> Why = {};

    [[nodiscard]] bool HasPassed() const noexcept
    {
        bool isWhyConsistent = true;
        for (const WhyResult& result : Why)
        {
            isWhyConsistent = isWhyConsistent == true && (result.IsRun == false || result.IsConsistent == true);
        }
        return Journey.Tick == 0 && Restored.Tick == 0 && Matrix.IsSeeded == true && Matrix.Failures == 0 &&
               Matrix.Sequences != 0 && isWhyConsistent == true;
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
        TickRecord record;
        if (TryApplyEvent(step.Input, inoutKey) == false ||
            driver.Step(driver.User, GetHeldActions(inoutKey), Conditions{}, record) == false)
        {
            return false;
        }
        const Observation expected = GetExpectedObservation(step, threshold);
        if (inoutDivergence.Tick == 0 && AreObservationsEqual(expected, record.Observed) == false)
        {
            inoutDivergence =
            {
                .Tick = static_cast<foundation::uint32>(row + 1),
                .Input = step.Input,
                .Expected = expected,
                .Observed = record.Observed,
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
                TickRecord record;
                if (driver.Step(driver.User, GetHeldActions(key), Conditions{}, record) == false)
                {
                    return false;
                }
                const Observation expected = GetExpectedMatrixObservation(freshInteractions, threshold);
                if (divergence.Tick == 0 && AreObservationsEqual(expected, record.Observed) == false)
                {
                    divergence =
                    {
                        .Tick = static_cast<foundation::uint32>(i + 1),
                        .Input = event,
                        .Expected = expected,
                        .Observed = record.Observed,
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

/// Records of one why-case, indexed by zero-based tick.
using WhyRecords = foundation::StaticArray<TickRecord, QUESTION_TICK>;

/// Explains one evaluated tick from its request evidence.
[[nodiscard]] constexpr Explanation ExplainEvaluation(const TickRecord& record, foundation::usize tick) noexcept
{
    Decision kind = Decision::Unrecorded;
    if (record.Request == RequestEvidence::None)
    {
        kind = Decision::BelowThreshold;
    }
    else if (record.Request == RequestEvidence::Requested)
    {
        kind =
            record.RequestStatus == runtime::behavior::CommandStatus::Accepted ? Decision::Opened : Decision::Rejected;
    }
    const Explanation explanation
    {
        .Kind = kind,
        .Tick = static_cast<foundation::uint32>(tick + 1),
        .Interactions = record.Observed.Interactions,
    };
    return explanation;
}

/// @brief Answers "why is the door closed at QUESTION_TICK?" from recorded ticks only.
///
/// The journey inputs say which ticks carried a fresh interaction; the records say what the target did with it.
/// The nearest decision is the last evaluation at or before the question tick. The earliest failed prerequisite is
/// the first fresh interaction that never reached the rule, else the first rejected request, else the nearest
/// evaluation's threshold; it is Undetermined when only missing request evidence could name it.
[[nodiscard]] constexpr WhyAnswer ExplainRecords(const WhyRecords& records) noexcept
{
    for (foundation::usize tick = 0; tick < QUESTION_TICK; ++tick)
    {
        if (records[tick].Observed.IsDoorOpen == true)
        {
            const Explanation opened
            {
                .Kind = Decision::Opened,
                .Tick = static_cast<foundation::uint32>(tick + 1),
                .Interactions = records[tick].Observed.Interactions,
            };
            return { .Nearest = opened, .Earliest = opened };
        }
    }
    WhyAnswer answer;
    for (foundation::usize tick = QUESTION_TICK; tick > 0; --tick)
    {
        if (records[tick - 1].IsEvaluated == true)
        {
            answer.Nearest = ExplainEvaluation(records[tick - 1], tick - 1);
            break;
        }
    }
    for (foundation::usize tick = 0; tick < QUESTION_TICK; ++tick)
    {
        if (IsDeclaredFreshInteraction(JOURNEY[tick].Input) == true && records[tick].IsEvaluated == false)
        {
            answer.Earliest =
            {
                .Kind = Decision::NotEvaluated,
                .Tick = static_cast<foundation::uint32>(tick + 1),
                .Interactions = records[tick].Observed.Interactions,
            };
            return answer;
        }
    }
    for (foundation::usize tick = 0; tick < QUESTION_TICK; ++tick)
    {
        if (records[tick].IsEvaluated == true && records[tick].Request == RequestEvidence::Requested &&
            records[tick].RequestStatus != runtime::behavior::CommandStatus::Accepted)
        {
            answer.Earliest = ExplainEvaluation(records[tick], tick);
            return answer;
        }
    }
    answer.Earliest = answer.Nearest;
    if (answer.Nearest.Kind == Decision::Unrecorded)
    {
        answer.Earliest = { .Kind = Decision::Undetermined, .Tick = 0, .Interactions = 0 };
    }
    return answer;
}

/// @brief Replays the first QUESTION_TICK journey inputs of every why-case in a fresh generation and explains each.
/// @return false when the target failed.
[[nodiscard]] inline bool RunWhy(const Driver& driver, foundation::uint32 threshold, Report& inoutReport) noexcept
{
    inoutReport.HasRequestEvidence = driver.HasRequestEvidence;
    for (foundation::usize index = 0; index < WHY_CASE_COUNT; ++index)
    {
        const WhyCase whyCase = static_cast<WhyCase>(index);
        WhyResult& result = inoutReport.Why[index];
        result = {};
        if (whyCase == WhyCase::Rejected && driver.CanLockDoor == false)
        {
            continue;
        }
        if (driver.Begin(driver.User) == false)
        {
            return false;
        }
        HostKey key;
        WhyRecords records = {};
        for (foundation::usize tick = 0; tick < QUESTION_TICK; ++tick)
        {
            if (TryApplyEvent(JOURNEY[tick].Input, key) == false ||
                driver.Step(driver.User, GetHeldActions(key), GetWhyConditions(whyCase, tick + 1), records[tick]) ==
                    false)
            {
                return false;
            }
        }
        result.IsRun = true;
        result.Answer = ExplainRecords(records);
        result.Execution = records[0].Execution;
        if (result.Answer.Nearest.Kind == Decision::Rejected)
        {
            result.RejectionStatus = records[result.Answer.Nearest.Tick - 1].RequestStatus;
        }
        const WhyAnswer& reviewed = GetExpectedWhy(whyCase, threshold);
        const WhyAnswer expected = driver.HasRequestEvidence == true ? reviewed : WithoutRequestEvidence(reviewed);
        result.IsConsistent =
            AreExplanationsEqual(expected.Nearest, result.Answer.Nearest) == true &&
            AreExplanationsEqual(expected.Earliest, result.Answer.Earliest) == true &&
            (result.Answer.Nearest.Kind != Decision::Rejected || result.RejectionStatus == REJECTED_STATUS);
    }
    return true;
}

/// @brief Runs the uninterrupted journey, the checkpointed journey, the input matrix and the why-cases.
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
    if (isCheckpointReviewed == true && RunMatrix(driver, threshold, outReport.Matrix) == false)
    {
        return false;
    }
    return RunWhy(driver, threshold, outReport);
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

inline void WriteExplanation(const Explanation& explanation) noexcept
{
    WriteText("{\"decision\":\"");
    WriteText(GetDecisionName(explanation.Kind));
    WriteText("\",\"tick\":");
    WriteNumber(explanation.Tick);
    WriteText(",\"interactions\":");
    WriteNumber(explanation.Interactions);
    WriteText("}");
}

/// Stable report name of a command admission status.
[[nodiscard]] constexpr const char* GetCommandStatusName(runtime::behavior::CommandStatus status) noexcept
{
    switch (status)
    {
        case runtime::behavior::CommandStatus::Accepted:
            return "Accepted";
        case runtime::behavior::CommandStatus::InvalidValue:
            return "InvalidValue";
        case runtime::behavior::CommandStatus::InvalidEntity:
            return "InvalidEntity";
        case runtime::behavior::CommandStatus::InvalidPhase:
            return "InvalidPhase";
        case runtime::behavior::CommandStatus::MissingCapability:
            return "MissingCapability";
        case runtime::behavior::CommandStatus::CapacityExceeded:
            return "CapacityExceeded";
    }
    return "unknown";
}

inline void WriteWhy(const Report& report) noexcept
{
    WriteText("{\"question_tick\":");
    WriteNumber(QUESTION_TICK);
    WriteText(",\"request_evidence\":");
    WriteText(report.HasRequestEvidence == true ? "true" : "false");
    WriteText(",\"cases\":[");
    for (foundation::usize index = 0; index < WHY_CASE_COUNT; ++index)
    {
        const WhyResult& result = report.Why[index];
        WriteText(index == 0 ? "{\"name\":\"" : ",{\"name\":\"");
        WriteText(GetWhyCaseName(static_cast<WhyCase>(index)));
        WriteText("\",\"run\":");
        WriteText(result.IsRun == true ? "true" : "false");
        if (result.IsRun == true)
        {
            WriteText(",\"execution\":");
            WriteNumber(result.Execution);
            WriteText(",\"nearest\":");
            WriteExplanation(result.Answer.Nearest);
            WriteText(",\"earliest\":");
            WriteExplanation(result.Answer.Earliest);
            if (result.Answer.Nearest.Kind == Decision::Rejected)
            {
                WriteText(",\"rejection\":\"");
                WriteText(GetCommandStatusName(result.RejectionStatus));
                WriteText("\"");
            }
            WriteText(",\"consistent\":");
            WriteText(result.IsConsistent == true ? "true" : "false");
        }
        WriteText("}");
    }
    WriteText("]}");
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
    WriteText("},\"why\":");
    WriteWhy(report);
    WriteText(",\"passed\":");
    WriteText(report.HasPassed() == true ? "true" : "false");
    WriteText("}");
}

/// Observations of every variant instance after one row.
using InstanceObservations = foundation::StaticArray<Observation, INSTANCE_COUNT>;

/// @brief Replay target of the two-instance variant. Every callback receives User and returns false only when the
/// target failed.
struct InstanceDriver
{
    void* User;
    /// Starts a fresh generation with every instance at the fixture's initial state.
    bool (*Begin)(void* user) noexcept;
    /// Captures a checkpoint of every instance.
    bool (*Save)(void* user) noexcept;
    /// Replaces the current generation with a fresh one restored from the last checkpoint.
    bool (*Restore)(void* user) noexcept;
    /// @brief Delivers one fresh interaction to one instance.
    ///
    /// Reports every instance's observation and whether each admitted door command named the receiving instance's
    /// own door.
    bool (*Interact)(void* user,
                     foundation::usize instance,
                     InstanceObservations& outObservations,
                     bool& outIsTargetOwn) noexcept;
};

/// First difference between the variant table and a replay.
struct InstanceDivergence
{
    /// One-based row of the first difference; 0 when the run matched.
    foundation::uint32 Row = 0;
    /// Instance whose observation differed, or the receiving instance when a command named another door.
    foundation::usize Instance = 0;
    Observation Expected;
    Observation Observed;
    bool IsTargetOwn = true;
};

/// Every replay of the two-instance variant.
struct InstanceReport
{
    foundation::uint32 Threshold = 0;
    InstanceDivergence Uninterrupted;
    /// Saved after INSTANCE_CHECKPOINT_ROWS and finished in a restored generation.
    InstanceDivergence Restored;

    [[nodiscard]] bool HasPassed() const noexcept
    {
        return Uninterrupted.Row == 0 && Restored.Row == 0;
    }
};

/// @brief Replays variant rows [firstRow, endRow), recording the first difference in inoutDivergence.
/// @return false when the target failed.
[[nodiscard]] inline bool ReplayInstances(const InstanceDriver& driver,
                                          foundation::uint32 threshold,
                                          foundation::usize firstRow,
                                          foundation::usize endRow,
                                          InstanceDivergence& inoutDivergence) noexcept
{
    for (foundation::usize row = firstRow; row < endRow; ++row)
    {
        const InstanceRow& step = INSTANCE_JOURNEY[row];
        InstanceObservations observed = {};
        bool isTargetOwn = false;
        if (driver.Interact(driver.User, step.Target, observed, isTargetOwn) == false)
        {
            return false;
        }
        for (foundation::usize instance = 0; instance < INSTANCE_COUNT && inoutDivergence.Row == 0; ++instance)
        {
            const Observation expected = GetExpectedInstanceObservation(step, instance, threshold);
            if (AreObservationsEqual(expected, observed[instance]) == false || isTargetOwn == false)
            {
                inoutDivergence =
                {
                    .Row = static_cast<foundation::uint32>(row + 1),
                    .Instance = isTargetOwn == true ? instance : step.Target,
                    .Expected = expected,
                    .Observed = observed[instance],
                    .IsTargetOwn = isTargetOwn,
                };
            }
        }
    }
    return true;
}

/// @brief Runs the variant uninterrupted, then saved after INSTANCE_CHECKPOINT_ROWS and finished in a restored
/// generation.
/// @return false when the target failed or the threshold is unsupported.
[[nodiscard]] inline bool
RunInstanceReplays(const InstanceDriver& driver, foundation::uint32 threshold, InstanceReport& outReport) noexcept
{
    outReport = {};
    outReport.Threshold = threshold;
    return IsSupportedThreshold(threshold) == true && driver.Begin(driver.User) == true &&
           ReplayInstances(driver, threshold, 0, INSTANCE_ROWS, outReport.Uninterrupted) == true &&
           driver.Begin(driver.User) == true &&
           ReplayInstances(driver, threshold, 0, INSTANCE_CHECKPOINT_ROWS, outReport.Restored) == true &&
           driver.Save(driver.User) == true && driver.Restore(driver.User) == true &&
           ReplayInstances(driver, threshold, INSTANCE_CHECKPOINT_ROWS, INSTANCE_ROWS, outReport.Restored) == true;
}

inline void WriteInstanceDivergence(const InstanceDivergence& divergence) noexcept
{
    WriteText("{\"first_divergent_row\":");
    WriteNumber(divergence.Row);
    if (divergence.Row != 0)
    {
        WriteText(",\"target\":");
        WriteNumber(INSTANCE_IDS[INSTANCE_JOURNEY[divergence.Row - 1].Target]);
        WriteText(",\"instance\":");
        WriteNumber(INSTANCE_IDS[divergence.Instance]);
        WriteText(",\"own_target\":");
        WriteText(divergence.IsTargetOwn == true ? "true" : "false");
        WriteText(",\"expected\":");
        WriteObservation(divergence.Expected);
        WriteText(",\"observed\":");
        WriteObservation(divergence.Observed);
    }
    WriteText("}");
}

/// @brief Writes the variant report as one JSON object; docs/architecture/behavior-s7.md#two-door-instances names
/// its fields.
inline void WriteInstanceReport(const InstanceReport& report) noexcept
{
    WriteText("{\"threshold\":");
    WriteNumber(report.Threshold);
    WriteText(",\"label\":\"");
    WriteText(INSTANCE_LABEL);
    WriteText("\",\"ids\":[");
    for (foundation::usize instance = 0; instance < INSTANCE_COUNT; ++instance)
    {
        WriteText(instance == 0 ? "" : ",");
        WriteNumber(INSTANCE_IDS[instance]);
    }
    WriteText("],\"rows\":");
    WriteNumber(INSTANCE_ROWS);
    WriteText(",\"checkpoint_row\":");
    WriteNumber(INSTANCE_CHECKPOINT_ROWS);
    WriteText(",\"uninterrupted\":");
    WriteInstanceDivergence(report.Uninterrupted);
    WriteText(",\"restored\":");
    WriteInstanceDivergence(report.Restored);
    WriteText(",\"passed\":");
    WriteText(report.HasPassed() == true ? "true" : "false");
    WriteText("}");
}
} // namespace ludus::s7::door
