#include "player_behavior.h"

#include "player_switch.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/logging/debug_text.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/platform/hosted_surface.h>

#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
#    include "door/contract.h"
#    include "light/contract.h"

#    include <new>
#    include <span>
#endif

namespace ludus::first_person
{
namespace
{
using namespace foundation;
LUDUS_DEFINE_LOG_CATEGORY(LOG_BEHAVIOR, "WorldBehavior");
constexpr float64 MAXIMUM_REACH = static_cast<float64>(content::scene_format::MAX_PLAYABLE_INTERACT_REACH_METRES);
constexpr float64 UNREACHABLE_DISTANCE_SQUARED = MAXIMUM_REACH * MAXIMUM_REACH + 1;
} // namespace

#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
namespace behavior = runtime::behavior;
// Both World Interact contracts give ToggleLight the same identity, phase and capability. The door contract adds a
// counter and OpenDoor. Packages cooked against the earlier light contract keep loading.
namespace light = interact_behavior;
namespace door = door_behavior;
constexpr behavior::Operation TOGGLE_LIGHT = light::Operations[0];
constexpr behavior::Operation OPEN_DOOR = door::Operations[1];
static_assert(door::Operations[0].Id == TOGGLE_LIGHT.Id && door::Operations[0].Phase == TOGGLE_LIGHT.Phase &&
              door::Operations[0].Capability == TOGGLE_LIGHT.Capability && OPEN_DOOR.Phase == TOGGLE_LIGHT.Phase);

struct PlayerBehavior::State final
{
    struct Binding final
    {
        const PlayerBehaviorBinding* Source;
        usize LightIndex = 0;
        float32 AuthoredIntensity = 0;
        behavior::Record PublishedState;
        bool HasDebugText = false;
    };

    /// Two bindings may share a door, so the scene and not the binding holds whether it is open.
    static bool IsDoorOpen(const Binding& binding, const PlayerScene& scene) noexcept
    {
        return binding.Source->DoorObjects.IsEmpty() == false &&
               scene.Items[binding.Source->DoorObjects[0]].IsIntentionallyExcluded == true;
    }

    static void SetDoorVisible(const Binding& binding, bool isVisible, PlayerScene& inoutScene) noexcept
    {
        for (const usize object : binding.Source->DoorObjects)
        {
            inoutScene.Items[object].IsIntentionallyExcluded = isVisible == false;
        }
    }

    Binding* FindNearest(math::Vector3d eyeWorld, float64& outDistanceSquared) noexcept
    {
        Binding* nearestOrNull = nullptr;
        outDistanceSquared = UNREACHABLE_DISTANCE_SQUARED;
        for (Binding& binding : Bindings)
        {
            if (binding.Source->Player.empty() == false)
            {
                continue;
            }
            const math::Vector3 origin = binding.Source->PositionWorld;
            const math::Vector3d offset = eyeWorld - math::Vector3d{static_cast<float64>(origin.X),
                                                                    static_cast<float64>(origin.Y),
                                                                    static_cast<float64>(origin.Z)};
            const float64 distanceSquared = math::Dot(offset, offset);
            const float64 reach = static_cast<float64>(binding.Source->ReachMetres);
            if (distanceSquared <= reach * reach && (nearestOrNull == nullptr || distanceSquared < outDistanceSquared))
            {
                nearestOrNull = &binding;
                outDistanceSquared = distanceSquared;
            }
        }
        return nearestOrNull;
    }

    void Publish(const logging::DebugTextSink& sink) noexcept
    {
        if (ChannelOrNull == nullptr)
        {
            return;
        }
        for (const logging::DebugUpdate& update : sink.GetUpdates())
        {
            if (ChannelOrNull->SendDebugText(update) != platform::HostedSurfaceStatus::Ok)
            {
                LUDUS_LOG_WARN(LOG_BEHAVIOR,
                               "Dropped project debug text. Reduce the number of updates per interaction.");
                break;
            }
        }
    }

    platform::HostedSurfaceChannel* ChannelOrNull = nullptr;
    uint64 Generation = 1;
    logging::DebugTextSink CandidateText;
    behavior::LuauProvider Provider;
    Array<Binding> Bindings;
    behavior::Record CandidateState;
    Binding* PendingOrNull = nullptr;
    BehaviorStage Stage;
    float32 PreviousIntensity = 0;
    bool WasEarthLightEnabled = false;
};
#else
struct PlayerBehavior::State final
{
};
#endif

PlayerBehavior::PlayerBehavior() noexcept = default;
PlayerBehavior::~PlayerBehavior() noexcept = default;

bool PlayerBehavior::Open(const PlayableSnapshot& snapshot, [[maybe_unused]] const PlayerScene& scene) noexcept
{
    if (snapshot.Behaviors.IsEmpty() == true)
    {
        return true;
    }
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    mState.Reset(new (std::nothrow) State);
    if (mState.Get() == nullptr || mState->Bindings.TryEnsureCapacity(snapshot.Behaviors.GetSize()) == false)
    {
        LUDUS_LOG_ERROR(LOG_BEHAVIOR,
                        "Could not allocate the World behavior session. Remove unused bindings and retry.");
        return false;
    }
    for (const PlayerBehaviorBinding& source : snapshot.Behaviors)
    {
        usize lightIndex = 0;
        while (lightIndex < scene.Lights.GetSize() && scene.Lights[lightIndex].SourceId != source.LightSourceId)
        {
            ++lightIndex;
        }
        if (lightIndex == scene.Lights.GetSize())
        {
            LUDUS_LOG_ERROR(LOG_BEHAVIOR, "{} / Interact Behavior: choose an enabled World Light.", source.Entity);
            return false;
        }
        if (mState->Bindings.TryAdd(
        {
            .Source = &source,
            .LightIndex = lightIndex,
            .AuthoredIntensity = scene.Lights[lightIndex].Intensity,
            .PublishedState = door::MakeState({}),
        }) == false)
        {
            return false;
        }
    }
    const std::span<const uint8> package{snapshot.BehaviorPackage.GetData(), snapshot.BehaviorPackage.GetSize()};
    behavior::Status loaded = mState->Provider.Load(door::SCHEMA, package);
    if (loaded != behavior::Status::Completed)
    {
        loaded = mState->Provider.Load(light::SCHEMA, package);
        for (State::Binding& binding : mState->Bindings)
        {
            binding.PublishedState = light::MakeState({});
            if (loaded == behavior::Status::Completed && binding.Source->DoorObjects.IsEmpty() == false)
            {
                LUDUS_LOG_ERROR(LOG_BEHAVIOR,
                                "{} / Interact Behavior: this script package cannot open Door {}. Clear Door, or cook "
                                "the scripts against the door contract from the Interact Behavior guide.",
                                binding.Source->Entity,
                                binding.Source->Door);
                return false;
            }
        }
    }
    if (loaded == behavior::Status::Completed)
    {
        LUDUS_LOG_INFO(LOG_BEHAVIOR, "Press E near an Interact Behavior to run its project script.");
        return true;
    }
    LUDUS_LOG_ERROR(LOG_BEHAVIOR,
                    "Cook the project scripts against the World Interact contract and prepare Play again.");
#else
    LUDUS_LOG_ERROR(LOG_BEHAVIOR, "Install an Editor and Raster player built with the optional Behavior provider.");
#endif
    return false;
}

void PlayerBehavior::SetDebugTarget([[maybe_unused]] platform::HostedSurfaceChannel* channelOrNull,
                                    [[maybe_unused]] uint64 generation) noexcept
{
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    if (mState.Get() == nullptr)
    {
        return;
    }
    if (mState->ChannelOrNull != nullptr)
    {
        for (usize index = 0; index < mState->Bindings.GetSize(); ++index)
        {
            if (mState->Bindings[index].HasDebugText == false)
            {
                continue;
            }
            logging::DebugTextSink retiring({ .Owner = index + 1, .Generation = mState->Generation });
            retiring.Retire();
            mState->Publish(retiring);
        }
    }
    mState->ChannelOrNull = channelOrNull;
    mState->Generation = generation;
#endif
}

float64 PlayerBehavior::GetReachableDistanceSquared([[maybe_unused]] math::Vector3d eyeWorld) noexcept
{
    float64 distanceSquared = UNREACHABLE_DISTANCE_SQUARED;
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    if (mState.Get() != nullptr && mState->PendingOrNull == nullptr)
    {
        static_cast<void>(mState->FindNearest(eyeWorld, distanceSquared));
    }
#endif
    return distanceSquared;
}

BehaviorStage PlayerBehavior::Interact([[maybe_unused]] math::Vector3d eyeWorld,
                                       [[maybe_unused]] uint64 tick,
                                       [[maybe_unused]] PlayerScene& inoutScene,
                                       [[maybe_unused]] const PlayerBehaviorBinding* carriedOrNull) noexcept
{
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    if (mState.Get() == nullptr || mState->PendingOrNull != nullptr)
    {
        return {};
    }
    float64 distanceSquared = 0;
    State::Binding* nearestOrNull = nullptr;
    if (carriedOrNull == nullptr)
    {
        nearestOrNull = mState->FindNearest(eyeWorld, distanceSquared);
    }
    else
    {
        for (State::Binding& binding : mState->Bindings)
        {
            if (binding.Source == carriedOrNull)
            {
                nearestOrNull = &binding;
                break;
            }
        }
    }
    if (nearestOrNull == nullptr)
    {
        return {};
    }

    // A doorway replaces the World within the same hosted Play session.
    const behavior::EntityRef target
    {
        .World = 1,
        .Session = 1,
        .Execution = mState->Generation,
        .Slot = static_cast<uint32>(nearestOrNull->LightIndex + 1),
        .Generation = 1,
    };
    const behavior::Invocation invocation
    {
        .Asset = nearestOrNull->Source->Asset,
        .Revision = nearestOrNull->Source->Revision,
        .Instance = static_cast<uint64>(nearestOrNull - mState->Bindings.GetData()) + 1,
        .World = target.World,
        .Session = target.Session,
        .Execution = target.Execution,
        .Tick = tick,
        .Phase = TOGGLE_LIGHT.Phase,
        // A binding without a door refuses OpenDoor as MissingCapability, which the script can read.
        .Capabilities = TOGGLE_LIGHT.Capability |
                        (nearestOrNull->Source->DoorObjects.IsEmpty() == false ? OPEN_DOOR.Capability : 0),
        .Config = light::MakeConfig({}),
        .State = nearestOrNull->PublishedState,
        .Event = light::MakeEvent({ .Light = target }),
    };
    uint32 lightSlot = target.Slot;
    const behavior::Services services
    {
        .User = &lightSlot,
        .IsAlive =
            [](void* context, behavior::EntityRef reference) noexcept {
                return reference.Slot == *static_cast<uint32*>(context) && reference.Generation == 1;
            },
    };
    behavior::Outcome outcome;
    behavior::Diagnostic diagnostic;
    if (mState->Provider.Invoke(invocation, services, outcome, diagnostic) != behavior::Status::Completed)
    {
        LUDUS_LOG_WARN(LOG_BEHAVIOR,
                       "{} / Interact Behavior asset {} rejected ({}): {}. Check its script and restart Play.",
                       nearestOrNull->Source->Entity,
                       invocation.Asset,
                       static_cast<uint32>(diagnostic.Code),
                       std::string_view(diagnostic.Message));
        return {};
    }
    BehaviorStage stage;
    for (uint32 index = 0; index < outcome.Count; ++index)
    {
        // Every toggle names this binding's one live target, so an even number cancels.
        if (outcome.Commands[index].Operation == TOGGLE_LIGHT.Id)
        {
            stage.HasLightChange = stage.HasLightChange == false;
        }
        else if (outcome.Commands[index].Operation == OPEN_DOOR.Id)
        {
            stage.HasDoorChange = State::IsDoorOpen(*nearestOrNull, inoutScene) == false;
        }
    }
    if (stage.HasLightChange == false && stage.HasDoorChange == false)
    {
        nearestOrNull->PublishedState = outcome.State;
        nearestOrNull->HasDebugText = nearestOrNull->HasDebugText == true || outcome.Debug.GetUpdates().GetSize() != 0;
        mState->Publish(outcome.Debug);
        LUDUS_LOG_INFO(LOG_BEHAVIOR,
                       "{} / Interact Behavior asset {} completed. The light kept its intensity.",
                       nearestOrNull->Source->Entity,
                       invocation.Asset);
        return {};
    }
    graphics::renderer::DirectLight& directLight = inoutScene.Lights[nearestOrNull->LightIndex];
    mState->CandidateState = outcome.State;
    mState->CandidateText = outcome.Debug;
    mState->PendingOrNull = nearestOrNull;
    mState->Stage = stage;
    mState->PreviousIntensity = directLight.Intensity;
    if (stage.HasDoorChange == true)
    {
        State::SetDoorVisible(*nearestOrNull, false, inoutScene);
    }
    if (stage.HasLightChange == false)
    {
        return stage;
    }
    if (PlayerScene::EarthLightState* earthOrNull = inoutScene.FindEarthLightOrNull(nearestOrNull->LightIndex);
        earthOrNull != nullptr)
    {
        mState->WasEarthLightEnabled = earthOrNull->IsEnabled;
        earthOrNull->IsEnabled = earthOrNull->IsEnabled == false;
    }
    else
    {
        TogglePlayerLight(nearestOrNull->AuthoredIntensity, directLight);
    }
    return stage;
#else
    return {};
#endif
}

void PlayerBehavior::Finish([[maybe_unused]] bool hasAcceptedScene,
                            [[maybe_unused]] PlayerScene& inoutScene,
                            [[maybe_unused]] gameplay::traversal::WalkingController& inoutWalk) noexcept
{
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    if (mState.Get() == nullptr || mState->PendingOrNull == nullptr)
    {
        return;
    }
    State::Binding& binding = *mState->PendingOrNull;
    graphics::renderer::DirectLight& directLight = inoutScene.Lights[binding.LightIndex];
    if (hasAcceptedScene == true)
    {
        binding.PublishedState = mState->CandidateState;
        binding.HasDebugText = binding.HasDebugText == true || mState->CandidateText.GetUpdates().GetSize() != 0;
        mState->Publish(mState->CandidateText);
        if (mState->Stage.HasLightChange == true)
        {
            LUDUS_LOG_INFO(LOG_BEHAVIOR,
                           "{} / Interact Behavior asset {}: light intensity {}.",
                           binding.Source->Entity,
                           binding.Source->Asset,
                           directLight.Intensity);
        }
        if (mState->Stage.HasDoorChange == true)
        {
            for (const usize object : binding.Source->DoorObjects)
            {
                static_cast<void>(inoutWalk.SetGroupEnabled(GetDoorColliderGroup(object), false));
            }
            LUDUS_LOG_INFO(LOG_BEHAVIOR,
                           "{} / Interact Behavior asset {}: opened Door {}.",
                           binding.Source->Entity,
                           binding.Source->Asset,
                           binding.Source->Door);
        }
    }
    else
    {
        directLight.Intensity = mState->PreviousIntensity;
        if (mState->Stage.HasDoorChange == true)
        {
            State::SetDoorVisible(binding, true, inoutScene);
        }
        if (PlayerScene::EarthLightState* earthOrNull = inoutScene.FindEarthLightOrNull(binding.LightIndex);
            earthOrNull != nullptr && mState->Stage.HasLightChange == true)
        {
            earthOrNull->IsEnabled = mState->WasEarthLightEnabled;
        }
        LUDUS_LOG_WARN(LOG_BEHAVIOR,
                       "{} / Interact Behavior asset {}: Raster rejected the change. Check the target Light and "
                       "Door, then press E to retry.",
                       binding.Source->Entity,
                       binding.Source->Asset);
    }
    mState->PendingOrNull = nullptr;
#endif
}
} // namespace ludus::first_person
