#include "player_behavior.h"

#include "player_switch.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/logging/debug_text.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/platform/hosted_surface.h>

#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
#    include "contract.h"

#    include <new>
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
namespace contract = interact_behavior;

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

    Binding* FindNearest(math::Vector3d eyeWorld, float64& outDistanceSquared) noexcept
    {
        Binding* nearestOrNull = nullptr;
        outDistanceSquared = UNREACHABLE_DISTANCE_SQUARED;
        for (Binding& binding : Bindings)
        {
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
                {&source, lightIndex, scene.Lights[lightIndex].Intensity, contract::MakeState({})}) == false)
        {
            return false;
        }
    }
    const behavior::Status loaded =
        mState->Provider.Load(contract::SCHEMA,
                              {snapshot.BehaviorPackage.GetData(), snapshot.BehaviorPackage.GetSize()});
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

bool PlayerBehavior::Interact([[maybe_unused]] math::Vector3d eyeWorld,
                              [[maybe_unused]] uint64 tick,
                              [[maybe_unused]] PlayerScene& inoutScene) noexcept
{
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    if (mState.Get() == nullptr || mState->PendingOrNull != nullptr)
    {
        return false;
    }
    float64 distanceSquared = 0;
    State::Binding* nearestOrNull = mState->FindNearest(eyeWorld, distanceSquared);
    if (nearestOrNull == nullptr)
    {
        return false;
    }

    // A doorway replaces the World within the same hosted Play session.
    const behavior::EntityRef light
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
        .World = light.World,
        .Session = light.Session,
        .Execution = light.Execution,
        .Tick = tick,
        .Phase = contract::Operations[0].Phase,
        .Capabilities = contract::Operations[0].Capability,
        .Config = contract::MakeConfig({}),
        .State = nearestOrNull->PublishedState,
        .Event = contract::MakeEvent({ .Light = light }),
    };
    uint32 lightSlot = light.Slot;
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
        return false;
    }
    if (outcome.Count == 0 || outcome.Count % 2 == 0)
    {
        // The fixed contract admits only ToggleLight on this binding's one live target. Even toggles cancel.
        nearestOrNull->PublishedState = outcome.State;
        nearestOrNull->HasDebugText = nearestOrNull->HasDebugText == true || outcome.Debug.GetUpdates().GetSize() != 0;
        mState->Publish(outcome.Debug);
        LUDUS_LOG_INFO(LOG_BEHAVIOR,
                       "{} / Interact Behavior asset {} completed. The light kept its intensity.",
                       nearestOrNull->Source->Entity,
                       invocation.Asset);
        return false;
    }
    graphics::renderer::DirectLight& target = inoutScene.Lights[nearestOrNull->LightIndex];
    mState->CandidateState = outcome.State;
    mState->CandidateText = outcome.Debug;
    mState->PendingOrNull = nearestOrNull;
    mState->PreviousIntensity = target.Intensity;
    if (PlayerScene::EarthLightState* earthOrNull = inoutScene.FindEarthLightOrNull(nearestOrNull->LightIndex);
        earthOrNull != nullptr)
    {
        mState->WasEarthLightEnabled = earthOrNull->IsEnabled;
        earthOrNull->IsEnabled = earthOrNull->IsEnabled == false;
    }
    else
    {
        TogglePlayerLight(nearestOrNull->AuthoredIntensity, target);
    }
    return true;
#else
    return false;
#endif
}

void PlayerBehavior::Finish([[maybe_unused]] bool hasAcceptedScene, [[maybe_unused]] PlayerScene& inoutScene) noexcept
{
#if defined(LUDUS_FIRST_PERSON_BEHAVIOR)
    if (mState.Get() == nullptr || mState->PendingOrNull == nullptr)
    {
        return;
    }
    State::Binding& binding = *mState->PendingOrNull;
    graphics::renderer::DirectLight& light = inoutScene.Lights[binding.LightIndex];
    if (hasAcceptedScene == true)
    {
        binding.PublishedState = mState->CandidateState;
        binding.HasDebugText = binding.HasDebugText == true || mState->CandidateText.GetUpdates().GetSize() != 0;
        mState->Publish(mState->CandidateText);
        LUDUS_LOG_INFO(LOG_BEHAVIOR,
                       "{} / Interact Behavior asset {}: light intensity {}.",
                       binding.Source->Entity,
                       binding.Source->Asset,
                       light.Intensity);
    }
    else
    {
        light.Intensity = mState->PreviousIntensity;
        if (PlayerScene::EarthLightState* earthOrNull = inoutScene.FindEarthLightOrNull(binding.LightIndex);
            earthOrNull != nullptr)
        {
            earthOrNull->IsEnabled = mState->WasEarthLightEnabled;
        }
        LUDUS_LOG_WARN(LOG_BEHAVIOR,
                       "{} / Interact Behavior asset {}: Raster rejected the light change. Check the target Light.",
                       binding.Source->Entity,
                       binding.Source->Asset);
    }
    mState->PendingOrNull = nullptr;
#endif
}
} // namespace ludus::first_person
