#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/runtime/behavior/behavior.h>

namespace ludus::runtime::behavior
{
/// Participant slot referenced by authored cues and entity arguments.
enum class DialogueActor : uint8
{
    None,      ///< No actor; used for scalar arguments.
    Player,    ///< Participant who chooses the response.
    Addressed, ///< Participant with whom the player is interacting.
};

/// Stable presentation references resolved by the game's localization and gesture adapters.
struct DialogueCue final
{
    uint32 Text = 0;                                ///< Text ID, or zero when the cue has no line.
    uint32 Gesture = 0;                             ///< Gesture ID, or zero when the cue has no gesture.
    DialogueActor Actor = DialogueActor::Addressed; ///< Speaker or performer of the cue.
};

/// Authored treatment of a selected choice.
enum class DialogueAction : uint8
{
    Follow,      ///< Follow the target immediately, or end the exchange at target zero.
    Repeat,      ///< Replay the current cue, including an active demonstration.
    Demonstrate, ///< Replay the node's authored demonstration.
    Confirm,     ///< Select an action requiring a separate confirm press.
};

/// A literal scalar or a participant reference in a Behavior operation signature.
struct DialogueArgument final
{
    uint32 Scalar = 0;                         ///< Uint32 or Boolean literal; zero for an entity argument.
    DialogueActor Actor = DialogueActor::None; ///< Participant for an Entity field; None for scalar fields.
};

/// One authored choice, identified within its node independently of label or order.
struct DialogueChoice final
{
    uint32 Id = 0;        ///< Nonzero choice ID, unique within its node.
    uint32 Text = 0;      ///< Nonzero localized label ID.
    uint32 Predicate = 0; ///< Game-owned availability predicate ID, or zero for unconditional.
    DialogueAction Action = DialogueAction::Follow; ///< Behavior on selection.
    uint32 Target = 0;    ///< Follow destination or accepted-command destination; zero ends the run.
    uint32 Operation = 0; ///< Behavior operation ID for Confirm, zero otherwise.
    BorrowedView<const DialogueArgument> Arguments; ///< Signature order for Confirm; empty otherwise.
    bool ShouldWaitForPresentation = false;         ///< Confirm must wait until the active cue completes.
};

/// An untimed choice node with optional entry and demonstration cues.
struct DialogueNode final
{
    uint32 Id = 0;                              ///< Nonzero node ID, unique within the definition.
    DialogueCue Line{};                         ///< Entry cue, empty when both IDs are zero.
    DialogueCue Demonstration{};                ///< Demonstration cue, required by any Demonstrate choice.
    BorrowedView<const DialogueChoice> Choices; ///< At least one authored choice, in presentation order.
};

/// Decoded immutable authored tables. All nested views borrow the same asset lifetime.
struct DialogueDefinition final
{
    uint32 Entry = 0;                       ///< Node opened by Begin.
    BorrowedView<const DialogueNode> Nodes; ///< Up to 256 nodes, each with up to 32 choices.
};

/// Known IDs from the game's current presentation and gameplay catalogs. Borrowed during preparation.
struct DialogueCatalog final
{
    BorrowedView<const uint32> Texts;      ///< Known line and label text IDs.
    BorrowedView<const uint32> Gestures;   ///< Known gesture IDs.
    BorrowedView<const uint32> Predicates; ///< Known choice availability predicate IDs.
};

/// Preparation failure category, identifying the offending entry with DialogueDiagnostic.
enum class DialogueError : uint8
{
    None,              ///< Preparation succeeded.
    InvalidContract,   ///< Repair the Behavior contract before preparing the dialogue.
    InvalidDefinition, ///< Repair invalid, empty, or oversized views or an invalid entry node.
    InvalidNode,       ///< Repair duplicate or zero node IDs, or an invalid node choice view.
    InvalidChoice,     ///< Repair an invalid choice, action or choice field combination.
    UnknownTarget,     ///< Point the branch at an existing node, or use zero to end the run.
    UnknownText,       ///< Supply the referenced line or label in the text catalog.
    UnknownGesture,    ///< Supply the referenced gesture in the gesture catalog.
    UnknownPredicate,  ///< Supply the referenced game predicate in the catalog.
    UnknownOperation,  ///< Reference a declared Behavior operation.
    InvalidArguments,  ///< Match the operation's argument signature and bounds.
};

/// First preparation error in authored table order. Zero means the field does not apply.
struct DialogueDiagnostic final
{
    DialogueError Error = DialogueError::None; ///< Error and repair category.
    uint32 Node = 0;                           ///< Affected node ID or invalid entry ID.
    uint32 Choice = 0;                         ///< Affected choice ID.
    uint32 Reference = 0;                      ///< Offending target, text, gesture, predicate, or operation ID.
};

/// Validated dialogue definition and Behavior contract; copying does not extend storage lifetime.
class PreparedDialogue final
{
public:
    /// Creates an empty value.
    PreparedDialogue() noexcept = default;

    /// Validates the tables and signature bindings without changing this object on failure.
    /// @note Keep the definition, nested views and contract storage immutable and alive through all runs.
    /// The catalog views are used only by this call.
    [[nodiscard]] DialogueDiagnostic
    Prepare(const DialogueDefinition& definition, const Contract& contract, const DialogueCatalog& catalog) noexcept;

private:
    friend class DialogueRunner;
    DialogueDefinition mDefinition;
    const Contract* mContractOrNull = nullptr;
};

/// Scope of the exchange. Both participants must belong to the same live Behavior execution.
struct DialogueAddress final
{
    uint64 Chapter = 0;    ///< Game-owned nonzero chapter or phase generation.
    EntityRef Player{};    ///< Participant making the choices.
    EntityRef Addressed{}; ///< Participant named by the interaction, including generation.
};

/// Current authoritative context. Supply fresh values when selecting and delivering commands.
struct DialogueContext final
{
    DialogueAddress Address{}; ///< Current chapter and participant identities.
    Services Entities{};       ///< Borrowed liveness callback, required for both participants.
    uint32 Phase = 0;          ///< Current Behavior operation phase.
    uint64 Capabilities = 0;   ///< Current Behavior operation capabilities.
    /// Pure predicate read using Entities.User. A missing callback makes guarded choices unavailable.
    bool (*IsAvailable)(void*, uint32, const DialogueAddress&) noexcept = nullptr;
};

/// Exact identity of a selection. Tickets are local to the issuing runner.
struct DialogueSelection final
{
    uint64 Run = 0;      ///< Exact run identity.
    uint64 Sequence = 0; ///< Changing the selected choice requires a fresh confirmation.
    uint32 Choice = 0;   ///< Stable ID of the selected authored choice.
    /// Compares all parts of the runner-local selection identity.
    [[nodiscard]] constexpr bool operator==(const DialogueSelection&) const noexcept = default;
};

/// A copied presentation start event for the game's HUD, subtitle or gesture adapter.
struct DialoguePresentation final
{
    uint64 Ticket = 0; ///< Nonzero for an active cue; changes on every replay and branch.
    uint64 Run = 0;    ///< Run whose cue started.
    EntityRef Actor{}; ///< Fully resolved speaker or performer.
    DialogueCue Cue{}; ///< Stable line and gesture references.
};

/// A copied, addressed command that the game may queue at its fixed tick boundary.
struct DialogueRequest final
{
    DialogueSelection Selection{}; ///< Once-only identity within the issuing runner.
    DialogueAddress Address{};     ///< Original chapter and participant generations.
    uint64 ConfirmedAfterTick = 0; ///< Completed simulation tick when the press was consumed.
    Command Action{};              ///< Typed Behavior command; Selection is its dialogue correlation key.
};

/// Recorded result of command application, independent of presentation completion.
struct DialogueOutcome final
{
    DialogueRequest Request{}; ///< Request whose terminal result was published; zero selection means no result.
    uint64 Tick = 0;           ///< Simulation tick that published the result.
    CommandStatus Admission = CommandStatus::InvalidValue; ///< Behavior validation at delivery.
    uint32 Reason = 0;      ///< Game-owned rejection reason ID, zero on success or Behavior rejection.
    bool IsApplied = false; ///< True only after the game applied its action.
};

/// Owner-thread dialogue state. Keeps one active run and at most one command in flight.
/// Callbacks must finish synchronously and must not reenter this runner. The runner allocates nothing.
class DialogueRunner final
{
public:
    /// Creates an idle runner with its confirm input released.
    DialogueRunner() noexcept = default;
    /// Runner-local identities cannot be copied to a second owner.
    DialogueRunner(const DialogueRunner&) = delete;
    /// Runner-local identities cannot be copied to a second owner.
    DialogueRunner& operator=(const DialogueRunner&) = delete;

    /// Opens a prepared dialogue and retires the previous run on success.
    /// Returns false for invalid input, identity exhaustion or while a claimed command awaits its result.
    [[nodiscard]] bool Begin(const PreparedDialogue& prepared, const DialogueContext& context) noexcept;
    /// Dismisses exactly this run, invalidating queued work and late cue completions.
    [[nodiscard]] bool Dismiss(uint64 run) noexcept;
    /// Retires the active run when the authoritative address or participant liveness changes.
    void Synchronize(const DialogueContext& context) noexcept;

    /// Returns the active run identity, or zero when idle.
    [[nodiscard]] uint64 GetRun() const noexcept;
    /// Returns the current authored node, or null when idle. The view borrows the prepared asset.
    [[nodiscard]] const DialogueNode* GetNode() const noexcept;
    /// Returns whether the current node exposes this choice in the supplied live context.
    /// An in-flight command keeps the node visible and locks selection.
    [[nodiscard]] bool IsChoiceAvailable(uint32 choice, const DialogueContext& context) const noexcept;
    /// Selects by stable choice ID in the expected run and node. Follow and replay actions take effect immediately.
    [[nodiscard]] bool Choose(uint64 run, uint32 node, uint32 choice, const DialogueContext& context) noexcept;
    /// Returns the selected confirmation ticket, or an empty ticket when there is no selection.
    [[nodiscard]] DialogueSelection GetSelection() const noexcept;
    /// Returns the current start event. Read after Begin, Choose, or an applied outcome to observe new cues.
    /// Consumers deliver each nonzero ticket once; a replacement ticket supersedes the previous cue.
    [[nodiscard]] DialoguePresentation GetPresentation() const noexcept;
    /// Ends only the matching active cue. Choice lifetime and gameplay are independent of cue completion.
    [[nodiscard]] bool CompletePresentation(uint64 ticket) noexcept;

    /// Feeds the physical confirm level even while idle. A release rearms the next press across runs.
    /// A rising edge consumes only an exact current selection and stages one request for a later tick.
    /// @param isPressed Current level from the owner's ordered physical input stream.
    /// @param observed Selection carried by the input event, captured from the view that originated it.
    /// @param completedTick Last completed simulation tick, or zero before the first tick.
    /// @param context Live context of the currently addressed interaction.
    /// @return True if this press staged a command. Invalid presses still consume their input edge.
    [[nodiscard]] bool SetConfirmPressed(bool isPressed,
                                         DialogueSelection observed,
                                         uint64 completedTick,
                                         const DialogueContext& context) noexcept;
    /// Copies the staged request once for delivery through the game's addressed mailbox.
    /// @param tick Fixed gameplay tick, strictly later than ConfirmedAfterTick.
    /// @param context Live context of the currently addressed interaction.
    /// @param outRequest Unchanged when no request can be taken. Retry mailbox admission with the same request.
    [[nodiscard]] bool TakeCommand(uint64 tick, const DialogueContext& context, DialogueRequest& outRequest) noexcept;
    /// Claims a delivered request once, just before authoritative mutation, after the mailbox checks cancellation.
    /// @param selection Correlation key from the delivered request.
    /// @param tick Delivery tick, at or after the take tick.
    /// @param context Live participants, phase and capabilities at delivery.
    /// @param outCommand Receives the runner's typed command only on success.
    /// A Behavior validation rejection publishes its outcome and leaves the choices open.
    [[nodiscard]] bool ClaimCommand(DialogueSelection selection,
                                    uint64 tick,
                                    const DialogueContext& context,
                                    Command& outCommand) noexcept;
    /// Publishes the claimed request's outcome at the claim tick. The game supplies a nonzero reason on rejection.
    /// Success follows the authored branch; rejection keeps its node and clears the selection for explicit repair.
    [[nodiscard]] bool PublishOutcome(DialogueSelection selection, uint64 tick, uint32 reason) noexcept;
    /// Returns the pending request before its outcome, or an empty request when no action is pending.
    [[nodiscard]] DialogueRequest GetPendingCommand() const noexcept;
    /// Returns the last terminal result from this run, retained while the player repairs or after a successful end.
    [[nodiscard]] DialogueOutcome GetOutcome() const noexcept;

private:
    enum class CommandState : uint8
    {
        Idle,
        Staged,
        Taken,
        Claimed,
    };

    [[nodiscard]] bool matches(const DialogueContext& context) const noexcept;
    void close() noexcept;
    void enter(uint32 node) noexcept;
    void present(const DialogueCue& cue, bool isDemonstration) noexcept;
    void finish(uint64 tick, CommandStatus admission, uint32 reason) noexcept;

    PreparedDialogue mPrepared;
    DialogueAddress mAddress{};
    const DialogueNode* mNodeOrNull = nullptr;
    const DialogueChoice* mChoiceOrNull = nullptr;
    DialogueSelection mSelection{};
    DialoguePresentation mPresentation{};
    DialogueRequest mRequest{};
    DialogueOutcome mOutcome{};
    uint64 mRun = 0;
    uint64 mLastIdentity = 0;
    uint64 mDeliveryTick = 0;
    CommandState mCommandState = CommandState::Idle;
    bool mIsConfirmPressed = false;
    bool mIsDemonstrating = false;
};
} // namespace ludus::runtime::behavior
