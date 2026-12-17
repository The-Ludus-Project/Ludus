#pragma once

// Reviewed S7 door replay fixture. It states the host input and the expected door
// outcome of the scripted-game encounter without reading the sequence asset, the
// generated script or provider output, so a cooked candidate and the packaged
// player are both checked against the same independent oracle. See
// docs/architecture/behavior-s7.md#door-replay-fixture.
//
// Thanks to Martin Monperrus, "Bootstrapping Coding Agents", author preprint
// section 4.2 (https://arxiv.org/html/2603.17399v1#S4.SS2), for writing down
// complete observable behavior before checking independent implementations, and
// to David Porfirio, Allison Sauppe, Aws Albarghouthi and Bilge Mutlu,
// "Authoring and Verifying Human-Robot Interactions", UIST 2018
// (https://pages.cs.wisc.edu/~aws/papers/uist18.pdf), for checking reachable
// interaction states against declared rules. Ludus applies both to one small,
// explicitly enumerated input corpus rather than a model checker.
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include "door_input.h"

namespace ludus::s7::door
{
/// One tick of host input on the interact key, before GameHost's focus normalization.
enum class Event : foundation::uint8
{
    Idle,      ///< The released key stays released.
    Press,     ///< The released key goes down while the window has focus.
    Hold,      ///< The pressed key stays down.
    Release,   ///< The pressed key goes up.
    FocusLoss, ///< Focus leaves and returns before the tick while the key keeps its state.
};
/// Number of Event values; the matrix enumerates every one at each position.
inline constexpr foundation::usize EVENT_COUNT = 5;

/// @brief Host model of the interact key.
///
/// Ludus::Input installs keys that are down at focus entry without a press edge and suppresses them until a
/// genuine release and press (K06), so GameHost reports such a key as released.
struct HostKey
{
    bool IsDown = false;
    bool IsSuppressed = false;
};

/// @brief Applies one event to the host key.
/// @return false, leaving the key unchanged, when the event is impossible from its state.
[[nodiscard]] constexpr bool TryApplyEvent(Event event, HostKey& inoutKey) noexcept
{
    switch (event)
    {
        case Event::Idle:
            return inoutKey.IsDown == false;
        case Event::Press:
            if (inoutKey.IsDown == true)
            {
                return false;
            }
            inoutKey = { .IsDown = true, .IsSuppressed = false };
            return true;
        case Event::Hold:
            return inoutKey.IsDown == true;
        case Event::Release:
            if (inoutKey.IsDown == false)
            {
                return false;
            }
            inoutKey = {};
            return true;
        case Event::FocusLoss:
            inoutKey.IsSuppressed = inoutKey.IsDown;
            return true;
    }
    return false;
}

/// HeldActions that GameHost passes to Update for the host key.
[[nodiscard]] constexpr foundation::uint32 GetHeldActions(const HostKey& key) noexcept
{
    return key.IsDown == true && key.IsSuppressed == false ? sample::INTERACT_ACTION : 0;
}

/// @brief Declared transition rule: only Press is a fresh interaction.
///
/// Holding, releasing, idling and a focus change never are, including a key held across the focus change.
[[nodiscard]] constexpr bool IsDeclaredFreshInteraction(Event event) noexcept
{
    return event == Event::Press;
}

/// Threshold of the saved two-interaction build.
inline constexpr foundation::uint32 ACCEPTED_THRESHOLD = 2;
/// Threshold of the requested outcome: the door opens on the third fresh interaction.
inline constexpr foundation::uint32 REQUESTED_THRESHOLD = 3;

/// Whether the fixture states outcomes for the threshold.
[[nodiscard]] constexpr bool IsSupportedThreshold(foundation::uint32 threshold) noexcept
{
    return threshold == ACCEPTED_THRESHOLD || threshold == REQUESTED_THRESHOLD;
}

/// @brief One reviewed tick of the door journey.
///
/// Counts are totals after the tick, from the initial state with no interactions and a closed door.
struct JourneyRow
{
    Event Input = Event::Idle;
    /// Fresh interactions counted so far.
    foundation::uint32 Interactions = 0;
    /// Door-open commands admitted so far with ACCEPTED_THRESHOLD.
    foundation::uint32 AcceptedCommands = 0;
    /// Door-open commands admitted so far with REQUESTED_THRESHOLD.
    foundation::uint32 RequestedCommands = 0;
};

/// Number of reviewed journey ticks.
inline constexpr foundation::usize JOURNEY_TICKS = 14;
/// Journey rows replayed before the checkpoint: two fresh interactions, then the key released.
inline constexpr foundation::usize CHECKPOINT_ROWS = 6;

/// @brief The reviewed journey.
///
/// Edges at ticks 2 and 5 reach the accepted threshold; the third edge at tick 7 reaches the requested one and is
/// followed by a held tick. A fourth edge, a focus change while held and a release show that the door stays at one
/// command and that a suppressed key is no fresh input.
inline constexpr foundation::StaticArray<JourneyRow, JOURNEY_TICKS> JOURNEY = {{
    { .Input = Event::Idle, .Interactions = 0, .AcceptedCommands = 0, .RequestedCommands = 0 },
    { .Input = Event::Press, .Interactions = 1, .AcceptedCommands = 0, .RequestedCommands = 0 },
    { .Input = Event::Hold, .Interactions = 1, .AcceptedCommands = 0, .RequestedCommands = 0 },
    { .Input = Event::Release, .Interactions = 1, .AcceptedCommands = 0, .RequestedCommands = 0 },
    { .Input = Event::Press, .Interactions = 2, .AcceptedCommands = 1, .RequestedCommands = 0 },
    { .Input = Event::Release, .Interactions = 2, .AcceptedCommands = 1, .RequestedCommands = 0 },
    { .Input = Event::Press, .Interactions = 3, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::Hold, .Interactions = 3, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::Release, .Interactions = 3, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::Press, .Interactions = 4, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::FocusLoss, .Interactions = 4, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::Hold, .Interactions = 4, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::Release, .Interactions = 4, .AcceptedCommands = 1, .RequestedCommands = 1 },
    { .Input = Event::Press, .Interactions = 5, .AcceptedCommands = 1, .RequestedCommands = 1 },
}};

/// What one Update produced, observed through the replay driver.
struct Observation
{
    foundation::uint32 Interactions = 0;
    /// Door-open commands admitted since the initial state.
    foundation::uint32 Commands = 0;
    bool IsDoorOpen = false;
};

[[nodiscard]] constexpr bool AreObservationsEqual(const Observation& left, const Observation& right) noexcept
{
    return left.Interactions == right.Interactions && left.Commands == right.Commands &&
           left.IsDoorOpen == right.IsDoorOpen;
}

/// Expected observation after a journey row; the door is open once any command was admitted.
[[nodiscard]] constexpr Observation GetExpectedObservation(const JourneyRow& row, foundation::uint32 threshold) noexcept
{
    const foundation::uint32 commands = threshold == REQUESTED_THRESHOLD ? row.RequestedCommands : row.AcceptedCommands;
    return { .Interactions = row.Interactions, .Commands = commands, .IsDoorOpen = commands != 0 };
}

/// @brief Expected observation inside the input matrix.
///
/// The matrix starts at the reviewed checkpoint state. Declared rule: a command may publish only on the fresh
/// interaction that reaches the threshold, and at most once.
/// @param freshInteractions Fresh interactions since the checkpoint.
[[nodiscard]] constexpr Observation GetExpectedMatrixObservation(foundation::uint32 freshInteractions,
                                                                 foundation::uint32 threshold) noexcept
{
    const foundation::uint32 interactions = JOURNEY[CHECKPOINT_ROWS - 1].Interactions + freshInteractions;
    const foundation::uint32 commands = interactions >= threshold ? 1 : 0;
    return { .Interactions = interactions, .Commands = commands, .IsDoorOpen = commands != 0 };
}

// The journey and the matrix declare the checkpoint state separately; they must agree.
static_assert(AreObservationsEqual(GetExpectedMatrixObservation(0, ACCEPTED_THRESHOLD),
                                   GetExpectedObservation(JOURNEY[CHECKPOINT_ROWS - 1], ACCEPTED_THRESHOLD)));
static_assert(AreObservationsEqual(GetExpectedMatrixObservation(0, REQUESTED_THRESHOLD),
                                   GetExpectedObservation(JOURNEY[CHECKPOINT_ROWS - 1], REQUESTED_THRESHOLD)));

/// Longest input sequence the matrix enumerates after the checkpoint.
inline constexpr foundation::usize MATRIX_MAX_EVENTS = 4;

/// Stable report name of an event.
[[nodiscard]] constexpr const char* GetEventName(Event event) noexcept
{
    switch (event)
    {
        case Event::Idle:
            return "idle";
        case Event::Press:
            return "press";
        case Event::Hold:
            return "hold";
        case Event::Release:
            return "release";
        case Event::FocusLoss:
            return "focus-loss";
    }
    return "unknown";
}

// Why-cases: explain a missing door opening from recorded decisions.
//
// Thanks to Andrew J. Ko and Brad A. Myers, "Designing the Whyline: A Debugging
// Interface for Asking Questions about Program Behavior", CHI 2004
// (https://www.cs.cmu.edu/afs/cs.cmu.edu/Web/People/marmalade/papers/Ko2004Whyline.pdf),
// and "Finding Causes of Program Output with the Java Whyline", CHI 2009
// (https://faculty.washington.edu/ajko/papers/Ko2009JavaWhylineUI.pdf), for
// starting from a missing output and walking back through recorded decisions to
// the conditions that prevented it. Ludus answers one fixed question about one
// door from a bounded trace rather than a full execution history.

/// Host conditions of one tick. Journey and matrix ticks use the defaults.
struct Conditions
{
    /// The host holds the encounter quiesced, as during an activation; Update delivers no invocation.
    bool IsQuiesced = false;
    /// @brief The door is locked: the host invokes the rule without the door capability.
    ///
    /// The rule still runs, and the provider's command admission rejects its door request with MissingCapability.
    bool IsDoorLocked = false;
};

/// @brief One-based tick the question asks about: where the requested rule opens the door in the journey.
///
/// Every why-case replays the first QUESTION_TICK journey inputs from the initial state.
inline constexpr foundation::usize QUESTION_TICK = 7;
static_assert(JOURNEY[QUESTION_TICK - 1].RequestedCommands == 1 && JOURNEY[QUESTION_TICK - 2].RequestedCommands == 0);
/// One-based tick of the second fresh interaction, which the quiesced case delivers during an activation.
inline constexpr foundation::usize QUIESCED_TICK = 5;
static_assert(JOURNEY[QUIESCED_TICK - 1].Input == Event::Press && QUIESCED_TICK < QUESTION_TICK);

/// Controlled variations of the journey that end with a closed door at QUESTION_TICK for the requested rule.
enum class WhyCase : foundation::uint8
{
    Journey,  ///< The reviewed journey without host conditions; the control.
    Quiesced, ///< The second fresh interaction arrives while the encounter is quiesced.
    Rejected, ///< The door is locked at QUESTION_TICK, so command admission rejects the rule's door request.
};
/// Number of WhyCase values.
inline constexpr foundation::usize WHY_CASE_COUNT = 3;

/// Host conditions of a why-case at a one-based tick.
[[nodiscard]] constexpr Conditions GetWhyConditions(WhyCase whyCase, foundation::usize tick) noexcept
{
    const Conditions conditions
    {
        .IsQuiesced = whyCase == WhyCase::Quiesced && tick == QUIESCED_TICK,
        .IsDoorLocked = whyCase == WhyCase::Rejected && tick == QUESTION_TICK,
    };
    return conditions;
}

/// Stable report name of a why-case.
[[nodiscard]] constexpr const char* GetWhyCaseName(WhyCase whyCase) noexcept
{
    switch (whyCase)
    {
        case WhyCase::Journey:
            return "journey";
        case WhyCase::Quiesced:
            return "quiesced";
        case WhyCase::Rejected:
            return "rejected";
    }
    return "unknown";
}

/// What recorded evidence says about one decision that bears on the door.
enum class Decision : foundation::uint8
{
    None,           ///< No fresh interaction reached the rule by the question tick.
    Opened,         ///< The door opened; there is no missing outcome to explain.
    NotEvaluated,   ///< A fresh interaction arrived while the encounter was quiesced; the rule did not run.
    BelowThreshold, ///< The rule ran and requested nothing.
    Rejected,       ///< The rule requested the door and the receiver rejected the command.
    Unrecorded,     ///< The rule ran without an admitted command, but the target records no request evidence.
    Undetermined,   ///< The recorded evidence cannot identify the failed prerequisite.
};

/// Stable report name of a decision.
[[nodiscard]] constexpr const char* GetDecisionName(Decision decision) noexcept
{
    switch (decision)
    {
        case Decision::None:
            return "none";
        case Decision::Opened:
            return "opened";
        case Decision::NotEvaluated:
            return "not-evaluated";
        case Decision::BelowThreshold:
            return "below-threshold";
        case Decision::Rejected:
            return "rejected";
        case Decision::Unrecorded:
            return "unrecorded";
        case Decision::Undetermined:
            return "undetermined";
    }
    return "unknown";
}

/// @brief One explained decision: what happened, at which one-based tick, and the interaction count after that tick.
///
/// Undetermined and None carry tick 0 and no interactions.
struct Explanation
{
    Decision Kind = Decision::None;
    foundation::uint32 Tick = 0;
    foundation::uint32 Interactions = 0;
};

[[nodiscard]] constexpr bool AreExplanationsEqual(const Explanation& left, const Explanation& right) noexcept
{
    return left.Kind == right.Kind && left.Tick == right.Tick && left.Interactions == right.Interactions;
}

/// @brief Reviewed answers to "why is the door closed at QUESTION_TICK?" for one case and threshold.
///
/// Nearest is the last recorded decision at or before the question tick; Earliest is the first prerequisite of the
/// opening that failed. They differ when an earlier interaction never reached the rule.
struct WhyAnswer
{
    Explanation Nearest;
    Explanation Earliest;
};

/// @brief Reviewed answers, indexed by WhyCase, for ACCEPTED_THRESHOLD and REQUESTED_THRESHOLD.
///
/// The accepted rule opens on the second fresh interaction that reaches it: tick 5, or tick 7 when tick 5 was
/// quiesced. The requested rule opens at tick 7 only in the control.
inline constexpr foundation::StaticArray<WhyAnswer, WHY_CASE_COUNT> ACCEPTED_WHY = {{
    {
        .Nearest = { .Kind = Decision::Opened, .Tick = 5, .Interactions = 2 },
        .Earliest = { .Kind = Decision::Opened, .Tick = 5, .Interactions = 2 },
    },
    {
        .Nearest = { .Kind = Decision::Opened, .Tick = 7, .Interactions = 2 },
        .Earliest = { .Kind = Decision::Opened, .Tick = 7, .Interactions = 2 },
    },
    {
        .Nearest = { .Kind = Decision::Opened, .Tick = 5, .Interactions = 2 },
        .Earliest = { .Kind = Decision::Opened, .Tick = 5, .Interactions = 2 },
    },
}};
/// Reviewed answers for REQUESTED_THRESHOLD; see ACCEPTED_WHY.
inline constexpr foundation::StaticArray<WhyAnswer, WHY_CASE_COUNT> REQUESTED_WHY = {{
    {
        .Nearest = { .Kind = Decision::Opened, .Tick = 7, .Interactions = 3 },
        .Earliest = { .Kind = Decision::Opened, .Tick = 7, .Interactions = 3 },
    },
    {
        .Nearest = { .Kind = Decision::BelowThreshold, .Tick = 7, .Interactions = 2 },
        .Earliest = { .Kind = Decision::NotEvaluated, .Tick = 5, .Interactions = 1 },
    },
    {
        .Nearest = { .Kind = Decision::Rejected, .Tick = 7, .Interactions = 3 },
        .Earliest = { .Kind = Decision::Rejected, .Tick = 7, .Interactions = 3 },
    },
}};

/// Reviewed answer for a case and a supported threshold.
[[nodiscard]] constexpr const WhyAnswer& GetExpectedWhy(WhyCase whyCase, foundation::uint32 threshold) noexcept
{
    const foundation::usize index = static_cast<foundation::usize>(whyCase);
    return threshold == REQUESTED_THRESHOLD ? REQUESTED_WHY[index] : ACCEPTED_WHY[index];
}

/// @brief The reviewed answer as a target that records no request evidence must report it.
///
/// Such a target cannot tell a rule that requested nothing from a rejected request, so both become Unrecorded,
/// and an earliest prerequisite that only request evidence identifies becomes Undetermined.
[[nodiscard]] constexpr WhyAnswer WithoutRequestEvidence(const WhyAnswer& answer) noexcept
{
    WhyAnswer result = answer;
    if (result.Nearest.Kind == Decision::BelowThreshold || result.Nearest.Kind == Decision::Rejected)
    {
        result.Nearest.Kind = Decision::Unrecorded;
    }
    if (result.Earliest.Kind == Decision::BelowThreshold || result.Earliest.Kind == Decision::Rejected)
    {
        result.Earliest = { .Kind = Decision::Undetermined, .Tick = 0, .Interactions = 0 };
    }
    return result;
}

// Two-instance variant: two doors bound to the same accepted structured sequence.
//
// Thanks to Giuseppe Desolda, Carmelo Ardito and Maristella Matera, "Empowering
// End Users to Customize their Smart Environments", ACM TOCHI 24(2)
// (https://doi.org/10.1145/3057859), for separating events, conditions and actions
// in rule composition, and to Blase Ur et al., "Practical Trigger-Action
// Programming in the Smart Home", CHI 2014
// (https://www.blaseur.com/papers/TriggerActionCHI14.pdf), for checking rule
// interpretation with concrete scenarios. The variant isolates one question: which
// instance supplies the condition a shared rule evaluates.

/// Number of door instances in the variant.
inline constexpr foundation::usize INSTANCE_COUNT = 2;
/// Display label both instances share; only their stable identities differ.
inline constexpr const char* INSTANCE_LABEL = "Door";
/// Stable instance identities, indexed like the per-instance counts.
inline constexpr foundation::StaticArray<foundation::uint64, INSTANCE_COUNT> INSTANCE_IDS = {{1, 2}};

/// @brief One fresh interaction of the variant and the reviewed counts after it.
///
/// Counts are per instance, indexed like INSTANCE_IDS. Commands count door-open commands admitted for that
/// instance's own door; a command that names another instance's door is a divergence.
struct InstanceRow
{
    /// Index of the instance that receives the fresh interaction.
    foundation::usize Target = 0;
    foundation::StaticArray<foundation::uint32, INSTANCE_COUNT> Interactions = {};
    foundation::StaticArray<foundation::uint32, INSTANCE_COUNT> AcceptedCommands = {};
    foundation::StaticArray<foundation::uint32, INSTANCE_COUNT> RequestedCommands = {};
};

/// Number of reviewed fresh interactions in the variant.
inline constexpr foundation::usize INSTANCE_ROWS = 5;
/// Rows replayed before the checkpoint: the first instance at two, the second at one.
inline constexpr foundation::usize INSTANCE_CHECKPOINT_ROWS = 3;

/// @brief The reviewed interleaving.
///
/// Before the checkpoint the first instance is one interaction short of the requested threshold and the second
/// two short. On the next two presses only the first instance opens with the requested rule while the second
/// advances to two without opening; the accepted rule opened the first instance on its second press and opens
/// the second on its second press.
inline constexpr foundation::StaticArray<InstanceRow, INSTANCE_ROWS> INSTANCE_JOURNEY = {{
    { .Target = 0, .Interactions = {{1, 0}}, .AcceptedCommands = {{0, 0}}, .RequestedCommands = {{0, 0}} },
    { .Target = 0, .Interactions = {{2, 0}}, .AcceptedCommands = {{1, 0}}, .RequestedCommands = {{0, 0}} },
    { .Target = 1, .Interactions = {{2, 1}}, .AcceptedCommands = {{1, 0}}, .RequestedCommands = {{0, 0}} },
    { .Target = 0, .Interactions = {{3, 1}}, .AcceptedCommands = {{1, 0}}, .RequestedCommands = {{1, 0}} },
    { .Target = 1, .Interactions = {{3, 2}}, .AcceptedCommands = {{1, 1}}, .RequestedCommands = {{1, 0}} },
}};

/// Expected observation of one instance after a variant row; its door is open once a command was admitted.
[[nodiscard]] constexpr Observation GetExpectedInstanceObservation(const InstanceRow& row,
                                                                   foundation::usize instance,
                                                                   foundation::uint32 threshold) noexcept
{
    const foundation::uint32 commands =
        threshold == REQUESTED_THRESHOLD ? row.RequestedCommands[instance] : row.AcceptedCommands[instance];
    const Observation observation
    {
        .Interactions = row.Interactions[instance],
        .Commands = commands,
        .IsDoorOpen = commands != 0,
    };
    return observation;
}
} // namespace ludus::s7::door
