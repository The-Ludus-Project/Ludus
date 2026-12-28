#pragma once

#include "character_motion.h"

namespace ludus::character_demo
{
/// One stretch of the fixed input script that captures and tests replay.
struct ScriptedInput final
{
    uint64 EndTick = 0;
    CharacterInput Input;
};
/// Idle, walk, run, turning walk, raise the tool while walking, pulse it, stand, and walk off again.
inline constexpr usize SCRIPT_PART_COUNT = 9;
inline constexpr foundation::StaticArray<ScriptedInput, SCRIPT_PART_COUNT> CHARACTER_SCRIPT{{
    {60, {}},
    {200, { .IsMoving = true }},
    {380, { .Turn = 0.35F, .IsMoving = true, .ShouldRun = true }},
    {500, { .Turn = 0.6F, .IsMoving = true }},
    {620, { .IsMoving = true, .ShouldAim = true, .ShouldFire = true }},
    {740, { .ShouldAim = true, .ShouldFire = true }},
    {800, {}},
    {900, { .Turn = -0.5F, .IsMoving = true }},
    {960, {}},
}};
/// The scripted input of a zero-based tick; the script repeats.
[[nodiscard]] constexpr CharacterInput GetScriptedInput(uint64 tick) noexcept
{
    const uint64 local = tick % CHARACTER_SCRIPT[CHARACTER_SCRIPT.GetSize() - 1].EndTick;
    for (const ScriptedInput& part : CHARACTER_SCRIPT)
    {
        if (local < part.EndTick)
        {
            return part.Input;
        }
    }
    return {};
}
} // namespace ludus::character_demo
