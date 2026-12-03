#include <ludus/runtime/behavior/dialogue.h>

#include "internal/command_validation.h"

namespace ludus::runtime::behavior
{
namespace
{
constexpr usize MAX_DIALOGUE_NODES = 256;
constexpr usize MAX_NODE_CHOICES = 32;
constexpr uint64 LAST_IDENTITY = ~uint64{0};

[[nodiscard]] const DialogueNode* FindNode(const DialogueDefinition& definition, uint32 id) noexcept
{
    for (const DialogueNode& node : definition.Nodes)
    {
        if (node.Id == id)
        {
            return &node;
        }
    }
    return nullptr;
}

[[nodiscard]] const DialogueChoice* FindChoice(const DialogueNode& node, uint32 id) noexcept
{
    for (const DialogueChoice& choice : node.Choices)
    {
        if (choice.Id == id)
        {
            return &choice;
        }
    }
    return nullptr;
}

[[nodiscard]] bool ContainsId(BorrowedView<const uint32> ids, uint32 id) noexcept
{
    for (const uint32 known : ids)
    {
        if (id == known)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsParticipant(DialogueActor actor) noexcept
{
    return actor == DialogueActor::Player || actor == DialogueActor::Addressed;
}

[[nodiscard]] bool HasCue(const DialogueCue& cue) noexcept
{
    return cue.Text != 0 || cue.Gesture != 0;
}

[[nodiscard]] DialogueDiagnostic CheckCue(const DialogueCue& cue, uint32 node, const DialogueCatalog& catalog) noexcept
{
    if (HasCue(cue) == false)
    {
        return {};
    }
    if (IsParticipant(cue.Actor) == false)
    {
        return {DialogueError::InvalidNode, node};
    }
    if (cue.Text != 0 && ContainsId(catalog.Texts, cue.Text) == false)
    {
        return {DialogueError::UnknownText, node, 0, cue.Text};
    }
    if (cue.Gesture != 0 && ContainsId(catalog.Gestures, cue.Gesture) == false)
    {
        return {DialogueError::UnknownGesture, node, 0, cue.Gesture};
    }
    return {};
}

[[nodiscard]] bool AreArgumentsValid(BorrowedView<const DialogueArgument> arguments,
                                     const Operation& operation) noexcept
{
    if (arguments.IsValid() == false || arguments.GetSize() != operation.Arguments.size())
    {
        return false;
    }
    for (usize index = 0; index < arguments.GetSize(); ++index)
    {
        const DialogueArgument& argument = arguments[index];
        const FieldSpec& field = operation.Arguments[index];
        if (field.Type == Kind::Entity)
        {
            if (IsParticipant(argument.Actor) == false || argument.Scalar != 0)
            {
                return false;
            }
        }
        else if (argument.Actor != DialogueActor::None || argument.Scalar < field.Min || argument.Scalar > field.Max)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] DialogueDiagnostic CheckChoice(const DialogueDefinition& definition,
                                             const DialogueCatalog& catalog,
                                             const Contract& contract,
                                             const DialogueNode& node,
                                             const DialogueChoice& choice) noexcept
{
    if (choice.Id == 0 || FindChoice(node, choice.Id) != &choice)
    {
        return {DialogueError::InvalidChoice, node.Id, choice.Id};
    }
    if (choice.Text == 0 || ContainsId(catalog.Texts, choice.Text) == false)
    {
        return {DialogueError::UnknownText, node.Id, choice.Id, choice.Text};
    }
    if (choice.Predicate != 0 && ContainsId(catalog.Predicates, choice.Predicate) == false)
    {
        return {DialogueError::UnknownPredicate, node.Id, choice.Id, choice.Predicate};
    }
    if (choice.Target != 0 && FindNode(definition, choice.Target) == nullptr)
    {
        return {DialogueError::UnknownTarget, node.Id, choice.Id, choice.Target};
    }
    if (choice.Action == DialogueAction::Confirm)
    {
        const Operation* operationOrNull = detail::FindOperation(contract, choice.Operation);
        if (operationOrNull == nullptr)
        {
            return {DialogueError::UnknownOperation, node.Id, choice.Id, choice.Operation};
        }
        if (AreArgumentsValid(choice.Arguments, *operationOrNull) == false)
        {
            return {DialogueError::InvalidArguments, node.Id, choice.Id, choice.Operation};
        }
        return {};
    }

    const bool isReplay = choice.Action == DialogueAction::Repeat || choice.Action == DialogueAction::Demonstrate;
    if ((isReplay == false && choice.Action != DialogueAction::Follow) || (isReplay == true && choice.Target != 0) ||
        (choice.Action == DialogueAction::Repeat && HasCue(node.Line) == false) ||
        (choice.Action == DialogueAction::Demonstrate && HasCue(node.Demonstration) == false) ||
        choice.Operation != 0 || choice.Arguments.IsEmpty() == false || choice.ShouldWaitForPresentation == true)
    {
        return {DialogueError::InvalidChoice, node.Id, choice.Id};
    }
    return {};
}

[[nodiscard]] bool AreEntitiesEqual(EntityRef first, EntityRef second) noexcept
{
    return first.World == second.World && first.Session == second.Session && first.Execution == second.Execution &&
           first.Slot == second.Slot && first.Generation == second.Generation;
}

[[nodiscard]] bool IsAddressLive(const DialogueContext& context) noexcept
{
    const DialogueAddress& address = context.Address;
    const EntityRef player = address.Player;
    const EntityRef addressed = address.Addressed;
    return address.Chapter != 0 && player.World != 0 && player.Session != 0 && player.Execution != 0 &&
           player.World == addressed.World && player.Session == addressed.Session &&
           player.Execution == addressed.Execution && player.Generation != 0 && addressed.Generation != 0 &&
           AreEntitiesEqual(player, addressed) == false && context.Entities.IsAlive != nullptr &&
           context.Entities.IsAlive(context.Entities.User, player) == true &&
           context.Entities.IsAlive(context.Entities.User, addressed) == true;
}

[[nodiscard]] EntityRef ResolveActor(DialogueActor actor, const DialogueAddress& address) noexcept
{
    return actor == DialogueActor::Player ? address.Player : address.Addressed;
}

[[nodiscard]] Command
MakeCommand(const Operation& operation, const DialogueChoice& choice, const DialogueAddress& address) noexcept
{
    Command command;
    command.Operation = operation.Id;
    command.Token = 1;
    command.Count = static_cast<uint32>(choice.Arguments.GetSize());
    for (uint32 index = 0; index < command.Count; ++index)
    {
        const DialogueArgument& argument = choice.Arguments[index];
        Value& value = command.Arguments[index];
        value.Type = operation.Arguments[index].Type;
        value.Scalar = argument.Scalar;
        if (value.Type == Kind::Entity)
        {
            value.Entity = ResolveActor(argument.Actor, address);
        }
    }
    return command;
}
} // namespace

DialogueDiagnostic PreparedDialogue::Prepare(const DialogueDefinition& definition,
                                             const Contract& contract,
                                             const DialogueCatalog& catalog) noexcept
{
    if (detail::IsContractValid(contract) == false)
    {
        return {DialogueError::InvalidContract};
    }
    if (definition.Nodes.IsValid() == false || definition.Nodes.IsEmpty() == true ||
        definition.Nodes.GetSize() > MAX_DIALOGUE_NODES || catalog.Texts.IsValid() == false ||
        catalog.Gestures.IsValid() == false || catalog.Predicates.IsValid() == false || definition.Entry == 0 ||
        FindNode(definition, definition.Entry) == nullptr)
    {
        return {DialogueError::InvalidDefinition, definition.Entry};
    }
    for (const DialogueNode& node : definition.Nodes)
    {
        if (node.Id == 0 || FindNode(definition, node.Id) != &node || node.Choices.IsValid() == false ||
            node.Choices.IsEmpty() == true || node.Choices.GetSize() > MAX_NODE_CHOICES)
        {
            return {DialogueError::InvalidNode, node.Id};
        }
        const DialogueDiagnostic line = CheckCue(node.Line, node.Id, catalog);
        if (line.Error != DialogueError::None)
        {
            return line;
        }
        const DialogueDiagnostic demonstration = CheckCue(node.Demonstration, node.Id, catalog);
        if (demonstration.Error != DialogueError::None)
        {
            return demonstration;
        }
        for (const DialogueChoice& choice : node.Choices)
        {
            const DialogueDiagnostic diagnostic = CheckChoice(definition, catalog, contract, node, choice);
            if (diagnostic.Error != DialogueError::None)
            {
                return diagnostic;
            }
        }
    }
    mDefinition = definition;
    mContractOrNull = &contract;
    return {};
}

bool DialogueRunner::Begin(const PreparedDialogue& prepared, const DialogueContext& context) noexcept
{
    if (mCommandState == CommandState::Claimed || prepared.mContractOrNull == nullptr ||
        mLastIdentity >= LAST_IDENTITY - 1 || IsAddressLive(context) == false)
    {
        return false;
    }
    close();
    mPrepared = prepared;
    mAddress = context.Address;
    mOutcome = {};
    mRun = ++mLastIdentity;
    enter(mPrepared.mDefinition.Entry);
    return true;
}

bool DialogueRunner::Dismiss(uint64 run) noexcept
{
    if (run == 0 || run != mRun || mCommandState == CommandState::Claimed)
    {
        return false;
    }
    close();
    return true;
}

void DialogueRunner::Synchronize(const DialogueContext& context) noexcept
{
    if (mRun != 0 && mCommandState != CommandState::Claimed && matches(context) == false)
    {
        close();
    }
}

uint64 DialogueRunner::GetRun() const noexcept
{
    return mRun;
}

const DialogueNode* DialogueRunner::GetNode() const noexcept
{
    return mNodeOrNull;
}

bool DialogueRunner::IsChoiceAvailable(uint32 choice, const DialogueContext& context) const noexcept
{
    if (mNodeOrNull == nullptr || mCommandState != CommandState::Idle || matches(context) == false)
    {
        return false;
    }
    const DialogueChoice* optionOrNull = FindChoice(*mNodeOrNull, choice);
    return optionOrNull != nullptr &&
           (optionOrNull->Predicate == 0 ||
            (context.IsAvailable != nullptr &&
             context.IsAvailable(context.Entities.User, optionOrNull->Predicate, mAddress) == true));
}

bool DialogueRunner::Choose(uint64 run, uint32 node, uint32 choice, const DialogueContext& context) noexcept
{
    if (run == 0 || run != mRun || mNodeOrNull == nullptr || node != mNodeOrNull->Id ||
        mLastIdentity >= LAST_IDENTITY - 1 || IsChoiceAvailable(choice, context) == false)
    {
        return false;
    }
    const DialogueChoice& option = *FindChoice(*mNodeOrNull, choice);
    switch (option.Action)
    {
        case DialogueAction::Follow:
            mChoiceOrNull = nullptr;
            mSelection = {};
            enter(option.Target);
            break;
        case DialogueAction::Repeat:
            present(mIsDemonstrating == true ? mNodeOrNull->Demonstration : mNodeOrNull->Line, mIsDemonstrating);
            break;
        case DialogueAction::Demonstrate:
            present(mNodeOrNull->Demonstration, true);
            break;
        case DialogueAction::Confirm:
            mChoiceOrNull = &option;
            mSelection = {mRun, ++mLastIdentity, option.Id};
            break;
    }
    return true;
}

DialogueSelection DialogueRunner::GetSelection() const noexcept
{
    return mSelection;
}

DialoguePresentation DialogueRunner::GetPresentation() const noexcept
{
    return mPresentation;
}

bool DialogueRunner::CompletePresentation(uint64 ticket) noexcept
{
    if (ticket == 0 || ticket != mPresentation.Ticket)
    {
        return false;
    }
    mPresentation = {};
    return true;
}

bool DialogueRunner::SetConfirmPressed(bool isPressed,
                                       DialogueSelection observed,
                                       uint64 completedTick,
                                       const DialogueContext& context) noexcept
{
    const bool wasPressed = mIsConfirmPressed;
    mIsConfirmPressed = isPressed;
    if (isPressed == false || wasPressed == true || mChoiceOrNull == nullptr || observed != mSelection ||
        mCommandState != CommandState::Idle || completedTick == LAST_IDENTITY || matches(context) == false ||
        (mChoiceOrNull->ShouldWaitForPresentation == true && mPresentation.Ticket != 0))
    {
        return false;
    }
    const Operation& operation = *detail::FindOperation(*mPrepared.mContractOrNull, mChoiceOrNull->Operation);
    mRequest = {mSelection, mAddress, completedTick, MakeCommand(operation, *mChoiceOrNull, mAddress)};
    mCommandState = CommandState::Staged;
    return true;
}

bool DialogueRunner::TakeCommand(uint64 tick, const DialogueContext& context, DialogueRequest& outRequest) noexcept
{
    if (mCommandState != CommandState::Staged || tick <= mRequest.ConfirmedAfterTick || matches(context) == false)
    {
        return false;
    }
    mDeliveryTick = tick;
    mCommandState = CommandState::Taken;
    outRequest = mRequest;
    return true;
}

bool DialogueRunner::ClaimCommand(DialogueSelection selection,
                                  uint64 tick,
                                  const DialogueContext& context,
                                  Command& outCommand) noexcept
{
    if (mCommandState != CommandState::Taken || selection != mRequest.Selection || tick < mDeliveryTick ||
        matches(context) == false)
    {
        return false;
    }
    const Invocation invocation =
    {
        .World = mAddress.Player.World,
        .Session = mAddress.Player.Session,
        .Execution = mAddress.Player.Execution,
        .Tick = tick,
        .Phase = context.Phase,
        .Capabilities = context.Capabilities,
    };
    const CommandStatus admission =
        detail::ValidateCommand(*mPrepared.mContractOrNull, invocation, context.Entities, mRequest.Action);
    if (admission != CommandStatus::Accepted)
    {
        finish(tick, admission, 0);
        return false;
    }
    mDeliveryTick = tick;
    mCommandState = CommandState::Claimed;
    outCommand = mRequest.Action;
    return true;
}

bool DialogueRunner::PublishOutcome(DialogueSelection selection, uint64 tick, uint32 reason) noexcept
{
    if (mCommandState != CommandState::Claimed || selection != mRequest.Selection || tick != mDeliveryTick)
    {
        return false;
    }
    finish(tick, CommandStatus::Accepted, reason);
    return true;
}

DialogueRequest DialogueRunner::GetPendingCommand() const noexcept
{
    return mRequest;
}

DialogueOutcome DialogueRunner::GetOutcome() const noexcept
{
    return mOutcome;
}

bool DialogueRunner::matches(const DialogueContext& context) const noexcept
{
    return mAddress.Chapter == context.Address.Chapter && AreEntitiesEqual(mAddress.Player, context.Address.Player) &&
           AreEntitiesEqual(mAddress.Addressed, context.Address.Addressed) && IsAddressLive(context) == true;
}

void DialogueRunner::close() noexcept
{
    mPrepared = {};
    mAddress = {};
    mNodeOrNull = nullptr;
    mChoiceOrNull = nullptr;
    mSelection = {};
    mPresentation = {};
    mRequest = {};
    mRun = 0;
    mDeliveryTick = 0;
    mCommandState = CommandState::Idle;
    mIsDemonstrating = false;
}

void DialogueRunner::enter(uint32 node) noexcept
{
    if (node == 0)
    {
        close();
        return;
    }
    mNodeOrNull = FindNode(mPrepared.mDefinition, node);
    present(mNodeOrNull->Line, false);
}

void DialogueRunner::present(const DialogueCue& cue, bool isDemonstration) noexcept
{
    mIsDemonstrating = isDemonstration;
    mPresentation = {};
    if (HasCue(cue) == true)
    {
        mPresentation = {++mLastIdentity, mRun, ResolveActor(cue.Actor, mAddress), cue};
    }
}

void DialogueRunner::finish(uint64 tick, CommandStatus admission, uint32 reason) noexcept
{
    const bool isApplied = admission == CommandStatus::Accepted && reason == 0;
    const uint32 target = mChoiceOrNull->Target;
    mOutcome = {mRequest, tick, admission, reason, isApplied};
    mChoiceOrNull = nullptr;
    mSelection = {};
    mRequest = {};
    mCommandState = CommandState::Idle;
    if (isApplied == true)
    {
        enter(target);
    }
}
} // namespace ludus::runtime::behavior
