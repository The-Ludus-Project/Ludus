#include "player_switch.h"

#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

namespace ludus::first_person
{
using namespace foundation;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_SWITCH, "WorldSwitch");

[[maybe_unused]] std::string_view GetDecisionCode(SwitchDecision decision) noexcept
{
    switch (decision)
    {
        case SwitchDecision::OutOfReach:
            return "out-of-reach";
        case SwitchDecision::Blocked:
            return "blocked";
        case SwitchDecision::StaleTarget:
            return "stale-target";
        case SwitchDecision::TurnedOn:
            return "on";
        case SwitchDecision::TurnedOff:
            return "off";
        case SwitchDecision::Rejected:
            return "rejected";
        case SwitchDecision::None:
        case SwitchDecision::Ready:
            return {};
    }
    return {};
}

math::Vector3d GetSwitchPosition(const PlayerSwitchBinding& rule) noexcept
{
    return {static_cast<float64>(rule.PositionWorld.X),
            static_cast<float64>(rule.PositionWorld.Y),
            static_cast<float64>(rule.PositionWorld.Z)};
}
} // namespace

bool PlayerSwitches::Open(const PlayableSnapshot& snapshot, PlayerScene& inoutScene) noexcept
{
    Array<Binding> bindings;
    if (bindings.TryEnsureCapacity(snapshot.Switches.GetSize()) == false)
    {
        return false;
    }
    for (const PlayerSwitchBinding& rule : snapshot.Switches)
    {
        usize index = 0;
        while (index < inoutScene.Lights.GetSize() && inoutScene.Lights[index].SourceId != rule.LightSourceId)
        {
            ++index;
        }
        if (index == inoutScene.Lights.GetSize() || inoutScene.Lights[index].Intensity <= 0)
        {
            LUDUS_LOG_ERROR(LOG_SWITCH,
                            "Switch {} target {} is unavailable. Choose a lit World Light and prepare Play.",
                            rule.SwitchSourceId,
                            rule.LightSourceId);
            return false;
        }
        if (bindings.TryAdd({rule, index, inoutScene.Lights[index].Intensity}) == false)
        {
            return false;
        }
    }
    for (const Binding& binding : bindings)
    {
        if (binding.Rule.ShouldStartOff == true)
        {
            inoutScene.Lights[binding.LightIndex].Intensity = 0;
        }
    }
    mBindings = Move(bindings);
    mPending = {};
    mWasHeld = false;
    mLastAttemptTick = 0;
    return true;
}

SwitchProbe PlayerSwitches::Probe(math::Vector3d eyeWorld,
                                  const gameplay::traversal::WalkingController& walk) const noexcept
{
    SwitchProbe nearest;
    SwitchProbe reachable;
    for (usize index = 0; index < mBindings.GetSize(); ++index)
    {
        const PlayerSwitchBinding& rule = mBindings[index].Rule;
        const math::Vector3d offsetWorld = GetSwitchPosition(rule) - eyeWorld;
        const float64 distanceSquared = math::Dot(offsetWorld, offsetWorld);
        const float64 reachMetres = static_cast<float64>(rule.ReachMetres);
        if (nearest.Decision == SwitchDecision::None || distanceSquared < nearest.DistanceSquared)
        {
            nearest = {SwitchDecision::OutOfReach, index, distanceSquared};
        }
        if (distanceSquared <= reachMetres * reachMetres &&
            (reachable.Decision == SwitchDecision::None || distanceSquared < reachable.DistanceSquared))
        {
            reachable = {SwitchDecision::Ready, index, distanceSquared};
        }
    }
    if (reachable.Decision == SwitchDecision::None)
    {
        return nearest;
    }
    // Resolve the intended switch before checking occlusion. A blocker must not redirect the press to a neighbor.
    if (walk.HasLineOfSight(GetSwitchPosition(mBindings[reachable.BindingIndex].Rule)) == false)
    {
        reachable.Decision = SwitchDecision::Blocked;
    }
    return reachable;
}

void PlayerSwitches::ObserveInput(const input::ActionState& action, [[maybe_unused]] uint64 tick) noexcept
{
    if (mBindings.IsEmpty() == true)
    {
        return;
    }
    const bool isHeld = action.Value != 0;
    if (action.Pressed == true)
    {
        LUDUS_LOG_INFO(LOG_SWITCH, "WorldSwitchInput {} pressed", tick);
    }
    else if (action.Cancelled == true)
    {
        LUDUS_LOG_INFO(LOG_SWITCH, "WorldSwitchInput {} cancelled", tick);
    }
    else if (isHeld == true && mWasHeld == false)
    {
        LUDUS_LOG_INFO(LOG_SWITCH, "WorldSwitchInput {} held", tick);
    }
    else if (action.Released == true)
    {
        LUDUS_LOG_INFO(LOG_SWITCH, "WorldSwitchInput {} released", tick);
    }
    else
    {
        mWasHeld = isHeld;
        return;
    }
    static_cast<void>(logging::LogSystem::Flush());
    // On the step after a fresh press, publish that the key is now held, without another attempt.
    mWasHeld = isHeld == true && action.Pressed == false;
}

bool PlayerSwitches::Stage(const SwitchProbe& probe, uint64 tick, PlayerScene& inoutScene) noexcept
{
    if (probe.Decision == SwitchDecision::None || mPending.Decision == SwitchDecision::Ready ||
        tick <= mLastAttemptTick)
    {
        return false;
    }
    mLastAttemptTick = tick;
    if (probe.Decision != SwitchDecision::Ready)
    {
        report(probe, probe.Decision, tick);
        return false;
    }
    const Binding& binding = mBindings[probe.BindingIndex];
    if (binding.LightIndex >= inoutScene.Lights.GetSize() ||
        inoutScene.Lights[binding.LightIndex].SourceId != binding.Rule.LightSourceId)
    {
        report(probe, SwitchDecision::StaleTarget, tick);
        return false;
    }
    graphics::renderer::DirectLight& light = inoutScene.Lights[binding.LightIndex];
    mPreviousIntensity = light.Intensity;
    TogglePlayerLight(binding.AuthoredIntensity, light);
    mPending = probe;
    return true;
}

void PlayerSwitches::Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept
{
    if (mPending.Decision != SwitchDecision::Ready)
    {
        return;
    }
    graphics::renderer::DirectLight& light = inoutScene.Lights[mBindings[mPending.BindingIndex].LightIndex];
    if (hasAcceptedScene == false)
    {
        light.Intensity = mPreviousIntensity;
    }
    const SwitchDecision accepted = light.Intensity > 0 ? SwitchDecision::TurnedOn : SwitchDecision::TurnedOff;
    report(mPending, hasAcceptedScene == true ? accepted : SwitchDecision::Rejected, mLastAttemptTick);
    mPending = {};
}

void PlayerSwitches::report([[maybe_unused]] const SwitchProbe& probe,
                            [[maybe_unused]] SwitchDecision decision,
                            [[maybe_unused]] uint64 tick) const noexcept
{
    [[maybe_unused]] const PlayerSwitchBinding& rule = mBindings[probe.BindingIndex].Rule;
    [[maybe_unused]] const bool hasResolvedTarget =
        decision != SwitchDecision::OutOfReach && decision != SwitchDecision::Blocked;
    LUDUS_LOG_INFO(LOG_SWITCH,
                   "WorldSwitchAttempt {} {} {} {} {} {}",
                   tick,
                   rule.SwitchSourceId,
                   hasResolvedTarget == true ? rule.LightSourceId : 0,
                   GetDecisionCode(decision),
                   math::Sqrt(probe.DistanceSquared),
                   rule.ReachMetres);
    static_cast<void>(logging::LogSystem::Flush());
}

void TogglePlayerLight(float32 authoredIntensity, graphics::renderer::DirectLight& inoutLight) noexcept
{
    inoutLight.Intensity = inoutLight.Intensity > 0 ? 0 : authoredIntensity;
}
} // namespace ludus::first_person
