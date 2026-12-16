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
} // namespace ludus::s7::door
