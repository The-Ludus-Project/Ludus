#include "authored_dialogue.h"

#include <ludus/foundation/base/core.h>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/world/entity_registry.h>

#include "internal/addressed_mailbox.h"

namespace dialogue_fixture
{
namespace
{
namespace camera = ludus::gameplay::camera;
namespace world = ludus::gameplay::world;
namespace demo = ludus::world_demo;

constexpr uint32 LANDMARK = 1;
constexpr uint32 REST = 2;
constexpr uint32 BAG = 3;
constexpr uint32 COMPANION_MAP = 4;
constexpr uint32 COMPANION_MAP_REVISED = 5;
constexpr uint32 LANDMARK_VERIFIED = 6;
constexpr uint32 BAG_TRANSFERRED = 7;
constexpr uint32 SHORT_LANDMARK = 8;
constexpr uint32 LANDMARK_WITH_GAZE = 9;

constexpr uint32 VERIFY_MARKER = 1;
constexpr uint32 REST_HERE = 2;
constexpr uint32 REST_AT_SHELTER = 3;
constexpr uint32 TRANSFER_BAG = 4;
constexpr uint32 CONFIRM_ACTION = 1;
constexpr uint32 REPEAT_LINE = 2;
constexpr uint32 SHOW_GESTURE = 3;
constexpr uint32 DECLINE = 4;
constexpr uint32 DEFER_REST = 2;
constexpr uint32 LANDMARK_AVAILABLE = 1;
constexpr uint32 REST_AVAILABLE = 2;
constexpr uint32 DEFERRAL_AVAILABLE = 3;
constexpr uint32 DAYLIGHT_REASON = 301;
constexpr uint32 BAG_REASON = 302;
constexpr uint32 REST_LABEL = 205;
constexpr uint32 REST_LABEL_SHORT = 208;
constexpr uint32 GIRL_LANDMARK_LINE = 101;
constexpr uint32 WIDOW_RESPONSE = 401;
constexpr uint32 TECHNICIAN_RESPONSE = 402;
constexpr uint32 LANDMARK_GAZE_GESTURE = 17;
constexpr uint32 LANDMARK_POINT_GESTURE = 11;
constexpr uint32 GAMEPLAY_PHASE = 1;
constexpr uint64 INTERACT = 1;
constexpr uint32 PARTICIPANT_COUNT = 3;
constexpr usize MAILBOX_CAPACITY = 4;
constexpr usize SCOPE_CAPACITY = 2;
constexpr uint64 SESSION = 1;
constexpr uint64 EXECUTION = 1;

constexpr FieldSpec STATE[] = {{1, "unused", Kind::Boolean, 0, 1, 0}};
constexpr FieldSpec ADDRESSED[] = {{1, "addressed", Kind::Entity}};
constexpr FieldSpec MARKER[] = {{1, "addressed", Kind::Entity}, {2, "marker", Kind::Uint32, 1, 1, 1}};
constexpr FieldSpec HANDOFF[] = {{1, "addressed", Kind::Entity}, {2, "receiver", Kind::Entity}};
constexpr Operation OPERATIONS[] = {
    {VERIFY_MARKER, "VerifyMarker", GAMEPLAY_PHASE, INTERACT, MARKER},
    {REST_HERE, "RestHere", GAMEPLAY_PHASE, INTERACT, ADDRESSED},
    {REST_AT_SHELTER, "RestAtShelter", GAMEPLAY_PHASE, INTERACT, ADDRESSED},
    {TRANSFER_BAG, "TransferBag", GAMEPLAY_PHASE, INTERACT, HANDOFF},
};
constexpr Contract CONTRACT =
{
    .Digest = "aa00000000000000000000000000000000000000000000000000000000000001",
    .Config = {},
    .State = STATE,
    .Event = {},
    .Operations = OPERATIONS,
};

enum class Profile : uint8
{
    Widow,
    Technician,
};

enum class Participant : uint8
{
    Traveler,
    Companion,
    Girl,
};

struct ChapterState final
{
    world::EntityId BagHolder{};
    uint32 Daylight = 2;
    bool IsMarkerVerified = false;
    bool IsRestNeeded = true;
    bool IsRestDeferred = false;
    [[nodiscard]] bool operator==(const ChapterState&) const noexcept = default;
};

[[nodiscard]] world::EntityId ToWorldEntity(EntityRef reference) noexcept
{
    return {reference.World, reference.Slot, reference.Generation};
}

class Game final
{
public:
    explicit Game(const AuthoredDialogue& authored, Profile profile) noexcept : mAuthored(authored), mProfile(profile)
    {
        LUDUS_REQUIRE(mRegistry.TryInitialize(PARTICIPANT_COUNT) == world::Status::Success);
        for (world::EntityId& entity : mActors)
        {
            LUDUS_REQUIRE(mRegistry.TryCreate(entity) == world::Status::Success);
        }
        State.BagHolder = getActor(Participant::Companion);
    }

    void Open(uint32 node, Participant addressed) noexcept
    {
        if (mScope != demo::CancellationToken{})
        {
            LUDUS_REQUIRE(mScopes.Close(mScope) == world::Status::Success);
        }
        mAddressed = addressed;
        LUDUS_REQUIRE(mScopes.Open(getActor(addressed), mScope) == world::Status::Success);
        PreparedDialogue prepared;
        LUDUS_REQUIRE(prepared.Prepare(mAuthored.GetDefinition(node), CONTRACT, mAuthored.GetCatalog()).Error ==
                      DialogueError::None);
        LUDUS_REQUIRE(Runner.Begin(prepared, GetContext()) == true);
    }

    [[nodiscard]] DialogueContext GetContext() noexcept
    {
        return
        {
            .Address = {mChapter, getReference(Participant::Traveler), getReference(mAddressed)},
            .Entities = {this, &Game::isAlive},
            .Phase = Phase,
            .Capabilities = INTERACT,
            .IsAvailable = &Game::isAvailable,
        };
    }

    [[nodiscard]] bool SetConfirm(bool isPressed, DialogueSelection observed = {}) noexcept
    {
        return Runner.SetConfirmPressed(isPressed, observed, Tick, GetContext());
    }

    void Choose(uint32 id) noexcept
    {
        const DialogueNode* nodeOrNull = Runner.GetNode();
        LUDUS_REQUIRE(nodeOrNull != nullptr &&
                      Runner.Choose(Runner.GetRun(), nodeOrNull->Id, id, GetContext()) == true);
    }

    void Dismiss() noexcept
    {
        LUDUS_REQUIRE(Runner.Dismiss(Runner.GetRun()) == true);
        LUDUS_REQUIRE(mScopes.Cancel(mScope) == true);
    }

    void AdvanceChapter() noexcept
    {
        LUDUS_REQUIRE(mScopes.Cancel(mScope) == true);
        ++mChapter;
        Runner.Synchronize(GetContext());
    }

    void ReplaceAddressedActor() noexcept
    {
        world::EntityId& entity = mActors[static_cast<usize>(mAddressed)];
        LUDUS_REQUIRE(mScopes.CancelOwnedBy(entity) == 1);
        LUDUS_REQUIRE(mRegistry.TryRelease(entity) == world::Status::Success);
        LUDUS_REQUIRE(mRegistry.TryCreate(entity) == world::Status::Success);
        Runner.Synchronize(GetContext());
    }

    void Advance(bool shouldDeliver = true, bool shouldRetry = false) noexcept
    {
        ++Tick;
        const camera::CameraControlView previous = View;
        const camera::CameraLookInput look = mProfile == Profile::Widow
                                                 ? camera::CameraLookInput{ .PointerDelta = {1.0F, 0.0F} }
                                                 : camera::CameraLookInput{ .PointerDelta = {-1.0F, 0.0F} };
        LUDUS_REQUIRE(camera::TryAdvanceControlView(previous, look, {}, 0.0, View) == camera::CameraStatus::Success);
        LUDUS_REQUIRE(View.Yaw != previous.Yaw);

        Runner.Synchronize(GetContext());
        DialogueRequest request;
        if (Runner.TakeCommand(Tick, GetContext(), request) == true)
        {
            LUDUS_REQUIRE(request.ConfirmedAfterTick + 1 == Tick);
            enqueue(request);
            if (shouldRetry == true)
            {
                enqueue(request);
            }
        }
        if (mMailbox.GetCaptured().IsEmpty() == true)
        {
            LUDUS_REQUIRE(mMailbox.Capture() == world::Status::Success);
        }
        if (shouldDeliver == false)
        {
            return;
        }
        for (const Mailbox::Message& message : mMailbox.GetCaptured())
        {
            const DialogueRequest& pending = message.Value;
            if (mScopes.IsCancelled(message.Scope) == true || mRegistry.IsActive(message.Target) == false)
            {
                continue;
            }
            Command command;
            if (Runner.ClaimCommand(pending.Selection, Tick, GetContext(), command) == true)
            {
                ++CommandCount;
                const uint32 reason = apply(command, message.Target);
                LUDUS_REQUIRE(Runner.PublishOutcome(pending.Selection, Tick, reason) == true);
                LUDUS_REQUIRE(Runner.PublishOutcome(pending.Selection, Tick, reason) == false);
            }
        }
        mMailbox.ReleaseCaptured();
    }

    [[nodiscard]] EntityRef GetCompanion() const noexcept
    {
        return getReference(Participant::Companion);
    }

    [[nodiscard]] EntityRef GetGirl() const noexcept
    {
        return getReference(Participant::Girl);
    }

    DialogueRunner Runner;
    ChapterState State;
    camera::CameraControlView View;
    uint64 Tick = 0;
    uint32 CommandCount = 0;
    uint32 Phase = GAMEPLAY_PHASE;

private:
    using Mailbox = demo::AddressedMailbox<DialogueRequest, MAILBOX_CAPACITY>;

    [[nodiscard]] static bool isAlive(void* user, EntityRef reference) noexcept
    {
        const Game& game = *static_cast<const Game*>(user);
        return reference.Session == SESSION && reference.Execution == EXECUTION &&
               game.mRegistry.IsActive(ToWorldEntity(reference));
    }

    [[nodiscard]] static bool isAvailable(void* user, uint32 predicate, const DialogueAddress& address) noexcept
    {
        const Game& game = *static_cast<const Game*>(user);
        if (ToWorldEntity(address.Addressed) != game.getActor(Participant::Girl))
        {
            return false;
        }
        switch (predicate)
        {
            case LANDMARK_AVAILABLE:
                return game.State.IsMarkerVerified == false;
            case REST_AVAILABLE:
                return game.State.IsRestNeeded == true && game.State.Daylight != 0;
            case DEFERRAL_AVAILABLE:
                return game.State.IsRestNeeded == true;
            default:
                return false;
        }
    }

    [[nodiscard]] world::EntityId getActor(Participant actor) const noexcept
    {
        return mActors[static_cast<usize>(actor)];
    }

    [[nodiscard]] EntityRef getReference(Participant actor) const noexcept
    {
        const world::EntityId entity = getActor(actor);
        return {entity.World, SESSION, EXECUTION, entity.Slot, entity.Generation};
    }

    void enqueue(const DialogueRequest& request) noexcept
    {
        uint64 token = 0;
        LUDUS_REQUIRE(mMailbox.Admit(ToWorldEntity(request.Address.Addressed),
                                     mScope,
                                     demo::MessageProducer::Gameplay,
                                     request.ConfirmedAfterTick,
                                     request,
                                     token) == world::Status::Success);
    }

    [[nodiscard]] uint32 apply(const Command& command, world::EntityId addressed) noexcept
    {
        LUDUS_REQUIRE(command.Token == 1 && command.Count != 0 && command.Arguments[0].Type == Kind::Entity &&
                      ToWorldEntity(command.Arguments[0].Entity) == addressed);
        if (command.Operation == TRANSFER_BAG)
        {
            LUDUS_REQUIRE(addressed == getActor(Participant::Companion) && command.Count == 2);
            const world::EntityId receiver = ToWorldEntity(command.Arguments[1].Entity);
            LUDUS_REQUIRE(receiver == getActor(Participant::Traveler));
            if (State.BagHolder != addressed)
            {
                return BAG_REASON;
            }
            State.BagHolder = receiver;
            return 0;
        }

        LUDUS_REQUIRE(addressed == getActor(Participant::Girl));
        switch (command.Operation)
        {
            case VERIFY_MARKER:
                LUDUS_REQUIRE(command.Count == 2 && command.Arguments[1].Type == Kind::Uint32 &&
                              command.Arguments[1].Scalar == 1 && State.IsMarkerVerified == false);
                State.IsMarkerVerified = true;
                return 0;
            case REST_HERE:
                if (State.IsRestNeeded == false || State.Daylight == 0)
                {
                    return DAYLIGHT_REASON;
                }
                --State.Daylight;
                State.IsRestNeeded = false;
                return 0;
            default:
                LUDUS_REQUIRE(command.Operation == REST_AT_SHELTER && State.IsRestNeeded == true);
                State.IsRestDeferred = true;
                return 0;
        }
    }

    const AuthoredDialogue& mAuthored;
    Profile mProfile;
    world::EntityRegistry mRegistry;
    StaticArray<world::EntityId, PARTICIPANT_COUNT> mActors{};
    Mailbox mMailbox;
    demo::CancellationScopes<SCOPE_CAPACITY> mScopes;
    demo::CancellationToken mScope{};
    uint64 mChapter = 1;
    Participant mAddressed = Participant::Girl;
};

void ExpectNode(const Game& game, uint32 node) noexcept
{
    const DialogueNode* activeOrNull = game.Runner.GetNode();
    LUDUS_REQUIRE(activeOrNull != nullptr && activeOrNull->Id == node);
}

void ExpectNoCommand(const Game& game, const ChapterState& original) noexcept
{
    LUDUS_REQUIRE(game.CommandCount == 0 && game.Runner.GetOutcome().Request.Selection.Run == 0 &&
                  game.State == original);
}

void ExpectOutcome(const Game& game, uint32 operation, DialogueSelection selection, uint32 reason) noexcept
{
    const DialogueOutcome outcome = game.Runner.GetOutcome();
    LUDUS_REQUIRE(outcome.Request.Action.Operation == operation && outcome.Request.Selection == selection &&
                  outcome.Tick == game.Tick && outcome.Admission == CommandStatus::Accepted &&
                  outcome.Reason == reason && outcome.IsApplied == (reason == 0));
}

void CheckPreparation(const AuthoredDialogue& authored) noexcept
{
    PreparedDialogue prepared;
    LUDUS_REQUIRE(prepared.Prepare(authored.GetDefinition(REST), CONTRACT, authored.GetCatalog()).Error ==
                  DialogueError::None);
    DialogueChoice choice = authored.NodeChoices[0][0];
    const DialogueNode node{ .Id = LANDMARK, .Choices = {&choice, 1} };
    const DialogueDefinition test{LANDMARK, {&node, 1}};

    const DialogueDiagnostic target = prepared.Prepare(test, CONTRACT, authored.GetCatalog());
    LUDUS_REQUIRE(target.Error == DialogueError::UnknownTarget && target.Node == LANDMARK &&
                  target.Choice == choice.Id && target.Reference == LANDMARK_VERIFIED);
    choice.Target = 0;
    const uint32 text = choice.Text;
    choice.Text = ~uint32{0};
    const DialogueDiagnostic label = prepared.Prepare(test, CONTRACT, authored.GetCatalog());
    LUDUS_REQUIRE(label.Error == DialogueError::UnknownText && label.Node == LANDMARK && label.Choice == choice.Id &&
                  label.Reference == choice.Text);
    choice.Text = text;
    choice.Operation = ~uint32{0};
    const DialogueDiagnostic command = prepared.Prepare(test, CONTRACT, authored.GetCatalog());
    LUDUS_REQUIRE(command.Error == DialogueError::UnknownOperation && command.Node == LANDMARK &&
                  command.Choice == choice.Id && command.Reference == choice.Operation);
    choice.Operation = VERIFY_MARKER;
    choice.Arguments = {};
    LUDUS_REQUIRE(prepared.Prepare(test, CONTRACT, authored.GetCatalog()).Error == DialogueError::InvalidArguments);

    Game game(authored, Profile::Widow);
    LUDUS_REQUIRE(game.Runner.Begin(prepared, game.GetContext()) == true);
    ExpectNode(game, REST);
}

void CheckLandmark(const AuthoredDialogue& authored, Profile profile, uint32 entry) noexcept
{
    Game game(authored, profile);
    const ChapterState original = game.State;
    game.Open(entry, Participant::Girl);
    const uint64 run = game.Runner.GetRun();
    const DialoguePresentation opening = game.Runner.GetPresentation();
    LUDUS_REQUIRE(ToWorldEntity(opening.Actor) == ToWorldEntity(game.GetGirl()));
    if (entry == LANDMARK || entry == LANDMARK_WITH_GAZE)
    {
        LUDUS_REQUIRE(opening.Cue.Text == GIRL_LANDMARK_LINE);
        const uint32 gesture = entry == LANDMARK_WITH_GAZE ? LANDMARK_GAZE_GESTURE : LANDMARK_POINT_GESTURE;
        LUDUS_REQUIRE(opening.Cue.Gesture == gesture);
    }
    game.Advance();
    game.Advance();
    ExpectNode(game, entry);
    LUDUS_REQUIRE(game.Runner.GetRun() == run && game.Runner.GetPresentation().Ticket == opening.Ticket);
    LUDUS_REQUIRE(game.Runner.IsChoiceAvailable(CONFIRM_ACTION, game.GetContext()) == true);
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection selection = game.Runner.GetSelection();
    game.Choose(SHOW_GESTURE);
    const DialoguePresentation firstDemo = game.Runner.GetPresentation();
    game.Choose(REPEAT_LINE);
    const DialoguePresentation secondDemo = game.Runner.GetPresentation();
    LUDUS_REQUIRE(firstDemo.Cue.Gesture == secondDemo.Cue.Gesture && secondDemo.Ticket != firstDemo.Ticket);
    LUDUS_REQUIRE(game.Runner.CompletePresentation(firstDemo.Ticket) == false &&
                  game.Runner.GetPresentation().Ticket == secondDemo.Ticket && game.Runner.GetSelection() == selection);
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == false);
    game.Advance();
    ExpectNoCommand(game, original);
    LUDUS_REQUIRE(game.Runner.CompletePresentation(secondDemo.Ticket) == true);
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == false && game.SetConfirm(false) == false);
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == true);
    const DialogueRequest pending = game.Runner.GetPendingCommand();
    LUDUS_REQUIRE(pending.ConfirmedAfterTick == game.Tick && pending.Selection == selection &&
                  pending.Action.Operation == VERIFY_MARKER &&
                  ToWorldEntity(pending.Address.Addressed) == ToWorldEntity(game.GetGirl()));
    DialogueRequest tooEarly;
    LUDUS_REQUIRE(game.Runner.TakeCommand(game.Tick, game.GetContext(), tooEarly) == false);
    ExpectNoCommand(game, original);
    game.Advance(true, true);
    ExpectOutcome(game, VERIFY_MARKER, selection, 0);
    ExpectNode(game, LANDMARK_VERIFIED);
    LUDUS_REQUIRE(game.Runner.Choose(run, entry, DECLINE, game.GetContext()) == false);
    const uint32 response = profile == Profile::Widow ? WIDOW_RESPONSE : TECHNICIAN_RESPONSE;
    LUDUS_REQUIRE(authored.GetText(response).empty() == false);
    LUDUS_REQUIRE(game.CommandCount == 1 && game.State.IsMarkerVerified == true &&
                  game.State.BagHolder == original.BagHolder);
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == false);
    game.Advance();
    LUDUS_REQUIRE(game.CommandCount == 1);
}

void CheckDeclineAndDismiss(const AuthoredDialogue& authored, Profile profile) noexcept
{
    Game game(authored, profile);
    const ChapterState original = game.State;
    game.Open(LANDMARK, Participant::Girl);
    game.Choose(DECLINE);
    LUDUS_REQUIRE(game.Runner.GetRun() == 0);
    game.Open(LANDMARK_WITH_GAZE, Participant::Girl);
    game.Choose(SHOW_GESTURE);
    const uint64 ticket = game.Runner.GetPresentation().Ticket;
    game.Dismiss();
    LUDUS_REQUIRE(game.Runner.CompletePresentation(ticket) == false && game.Runner.GetRun() == 0 &&
                  game.SetConfirm(true) == false);
    game.Advance();
    ExpectNoCommand(game, original);
}

void CheckRestRepair(const AuthoredDialogue& authored, Profile profile) noexcept
{
    Game game(authored, profile);
    game.Open(REST, Participant::Girl);
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection preview = game.Runner.GetSelection();
    game.State.Daylight = 0;
    const ChapterState unavailable = game.State;
    LUDUS_REQUIRE(game.Runner.IsChoiceAvailable(CONFIRM_ACTION, game.GetContext()) == false);
    LUDUS_REQUIRE(game.SetConfirm(true, preview) == true);
    game.Advance();
    ExpectOutcome(game, REST_HERE, preview, DAYLIGHT_REASON);
    ExpectNode(game, REST);
    LUDUS_REQUIRE(game.State == unavailable && game.CommandCount == 1 &&
                  authored.GetText(game.Runner.GetOutcome().Reason).empty() == false);
    LUDUS_REQUIRE(game.Runner.IsChoiceAvailable(DEFER_REST, game.GetContext()) == true);
    game.Choose(DEFER_REST);
    const DialogueSelection alternative = game.Runner.GetSelection();
    LUDUS_REQUIRE(game.SetConfirm(true, alternative) == false && game.SetConfirm(false) == false);
    LUDUS_REQUIRE(game.SetConfirm(true, preview) == false && game.SetConfirm(true, alternative) == false);
    game.Advance();
    LUDUS_REQUIRE(game.CommandCount == 1 && game.State == unavailable &&
                  game.Runner.GetOutcome().Request.Selection == preview);
    LUDUS_REQUIRE(game.SetConfirm(false) == false && game.SetConfirm(true, alternative) == true);
    game.Advance(true, true);
    ExpectOutcome(game, REST_AT_SHELTER, alternative, 0);
    LUDUS_REQUIRE(game.CommandCount == 2 && game.State.Daylight == 0 && game.State.IsRestNeeded == true &&
                  game.State.IsRestDeferred == true);
}

[[nodiscard]] uint32
RunRestView(const AuthoredDialogue& authored, Profile profile, bool shouldRelabel, bool shouldCancel) noexcept
{
    Game game(authored, profile);
    const ChapterState original = game.State;
    game.Open(REST, Participant::Girl);
    ExpectNode(game, REST);
    const BorrowedView<const DialogueChoice> choices = game.Runner.GetNode()->Choices;
    LUDUS_REQUIRE(choices.GetSize() > 1);
    for (usize position = 0; position < choices.GetSize(); ++position)
    {
        const usize index = shouldRelabel == true ? choices.GetSize() - position - 1 : position;
        const DialogueChoice& choice = choices[index];
        const uint32 label = shouldRelabel == true && choice.Id == CONFIRM_ACTION ? REST_LABEL_SHORT : choice.Text;
        LUDUS_REQUIRE(authored.GetText(label).empty() == false);
        if (label == REST_LABEL || label == REST_LABEL_SHORT)
        {
            game.Choose(choice.Id);
        }
    }
    const DialogueSelection selection = game.Runner.GetSelection();
    LUDUS_REQUIRE(selection.Choice == CONFIRM_ACTION);
    if (shouldCancel == true)
    {
        game.Dismiss();
        LUDUS_REQUIRE(game.SetConfirm(true, selection) == false);
        game.Advance();
        ExpectNoCommand(game, original);
        return game.State.Daylight;
    }
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == true);
    game.Advance(true, true);
    ExpectOutcome(game, REST_HERE, selection, 0);
    LUDUS_REQUIRE(game.CommandCount == 1 && game.State.Daylight == original.Daylight - 1 &&
                  game.State.IsRestNeeded == false && game.State.BagHolder == original.BagHolder);
    return game.State.Daylight;
}

void CheckBag(const AuthoredDialogue& authored, Profile profile, bool shouldReject) noexcept
{
    Game game(authored, profile);
    game.Open(REST, Participant::Girl);
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection old = game.Runner.GetSelection();
    LUDUS_REQUIRE(game.SetConfirm(true, old) == true);
    game.Open(BAG, Participant::Companion);
    game.Choose(SHOW_GESTURE);
    game.Choose(REPEAT_LINE);
    if (shouldReject == true)
    {
        game.State.BagHolder = ToWorldEntity(game.GetContext().Address.Player);
    }
    const ChapterState original = game.State;
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection selection = game.Runner.GetSelection();
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == false && game.SetConfirm(false) == false);
    LUDUS_REQUIRE(game.SetConfirm(true, old) == false && game.SetConfirm(false) == false);
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == true);
    game.Advance(false, true);
    game.Advance(false);
    ExpectNoCommand(game, original);
    ExpectNode(game, BAG);
    LUDUS_REQUIRE(game.Runner.GetPendingCommand().Selection == selection &&
                  ToWorldEntity(game.Runner.GetPendingCommand().Address.Addressed) ==
                      ToWorldEntity(game.GetCompanion()));
    game.Advance();
    ExpectOutcome(game, TRANSFER_BAG, selection, shouldReject == true ? BAG_REASON : 0);
    LUDUS_REQUIRE(game.CommandCount == 1);
    if (shouldReject == true)
    {
        ExpectNode(game, BAG);
        LUDUS_REQUIRE(game.State == original && game.Runner.IsChoiceAvailable(DECLINE, game.GetContext()) == true);
    }
    else
    {
        ExpectNode(game, BAG_TRANSFERRED);
        LUDUS_REQUIRE(game.State.BagHolder == ToWorldEntity(game.GetContext().Address.Player));
    }
}

enum class Retirement : uint8
{
    Dismiss,
    Chapter,
    Participant,
};

void CheckCapturedCancellation(const AuthoredDialogue& authored, Profile profile, Retirement retirement) noexcept
{
    Game game(authored, profile);
    const ChapterState original = game.State;
    game.Open(REST, Participant::Girl);
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection old = game.Runner.GetSelection();
    LUDUS_REQUIRE(game.SetConfirm(true, old) == true);
    game.Advance(false);
    switch (retirement)
    {
        case Retirement::Dismiss:
            game.Dismiss();
            break;
        case Retirement::Chapter:
            game.AdvanceChapter();
            break;
        case Retirement::Participant:
            game.ReplaceAddressedActor();
            break;
    }
    LUDUS_REQUIRE(game.Runner.GetRun() == 0);
    game.Open(REST, Participant::Girl);
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection replacement = game.Runner.GetSelection();
    LUDUS_REQUIRE(game.SetConfirm(true, replacement) == false && game.SetConfirm(false) == false);
    LUDUS_REQUIRE(game.SetConfirm(true, old) == false);
    game.Advance();
    ExpectNoCommand(game, original);
    LUDUS_REQUIRE(game.SetConfirm(false) == false && game.SetConfirm(true, replacement) == true);
    game.Advance();
    ExpectOutcome(game, REST_HERE, replacement, 0);
    LUDUS_REQUIRE(game.CommandCount == 1 && game.State.Daylight == original.Daylight - 1);
}

void CheckPhaseRejection(const AuthoredDialogue& authored, Profile profile) noexcept
{
    Game game(authored, profile);
    const ChapterState original = game.State;
    game.Open(REST, Participant::Girl);
    game.Choose(CONFIRM_ACTION);
    const DialogueSelection selection = game.Runner.GetSelection();
    LUDUS_REQUIRE(game.SetConfirm(true, selection) == true);
    game.Phase = 0;
    game.Advance();
    const DialogueOutcome outcome = game.Runner.GetOutcome();
    LUDUS_REQUIRE(outcome.Admission == CommandStatus::InvalidPhase && outcome.IsApplied == false &&
                  outcome.Request.Selection == selection && outcome.Tick == game.Tick && game.CommandCount == 0 &&
                  game.State == original);
    ExpectNode(game, REST);
}

void CheckCompanionPerspective(const AuthoredDialogue& authored, Profile profile) noexcept
{
    Game game(authored, profile);
    const ChapterState original = game.State;
    game.Open(COMPANION_MAP, Participant::Companion);
    const DialoguePresentation first = game.Runner.GetPresentation();
    game.Open(COMPANION_MAP_REVISED, Participant::Companion);
    const DialoguePresentation revised = game.Runner.GetPresentation();
    LUDUS_REQUIRE(ToWorldEntity(first.Actor) == ToWorldEntity(game.GetCompanion()) &&
                  ToWorldEntity(first.Actor) == ToWorldEntity(revised.Actor) && first.Cue.Text != revised.Cue.Text &&
                  authored.GetText(first.Cue.Text) != authored.GetText(revised.Cue.Text));
    game.Choose(CONFIRM_ACTION);
    LUDUS_REQUIRE(game.Runner.GetRun() == 0);
    game.Advance();
    ExpectNoCommand(game, original);
    // Each response profile still runs the girl's stable verification choice and observes its typed outcome.
    CheckLandmark(authored, profile, LANDMARK);
}
} // namespace
} // namespace dialogue_fixture

int main()
{
    using namespace dialogue_fixture;
    AuthoredDialogue authored;
    LoadAuthoredDialogue(authored);
    CheckPreparation(authored);
    constexpr Profile PROFILES[] = {Profile::Widow, Profile::Technician};
    for (const Profile profile : PROFILES)
    {
        CheckCompanionPerspective(authored, profile);
        CheckLandmark(authored, profile, SHORT_LANDMARK);
        CheckLandmark(authored, profile, LANDMARK_WITH_GAZE);
        CheckDeclineAndDismiss(authored, profile);
        CheckRestRepair(authored, profile);
        const uint32 defaultView = RunRestView(authored, profile, false, false);
        LUDUS_REQUIRE(RunRestView(authored, profile, true, false) == defaultView);
        static_cast<void>(RunRestView(authored, profile, true, true));
        CheckBag(authored, profile, false);
        CheckBag(authored, profile, true);
        CheckCapturedCancellation(authored, profile, Retirement::Dismiss);
        CheckCapturedCancellation(authored, profile, Retirement::Chapter);
        CheckCapturedCancellation(authored, profile, Retirement::Participant);
        CheckPhaseRejection(authored, profile);
    }
}
