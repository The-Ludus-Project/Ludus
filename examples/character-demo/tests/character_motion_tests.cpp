#include "character_motion.h"
#include "character_script.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::character_demo;
using ludus::animation::ContactPhase;
using ludus::animation::SolveResult;
using ludus::foundation::StaticArray;
namespace math = ludus::foundation::math;

/// Support hand to fore grip, above float32 rounding of the arm solve.
constexpr float32 GRIP_METRES = 1e-4F;
/// Planted sole to its captured anchor.
constexpr float32 ANCHOR_METRES = 2e-3F;
constexpr uint64 SCRIPT_TICKS = CHARACTER_SCRIPT[CHARACTER_SCRIPT.GetSize() - 1].EndTick;

CharacterMotion Prepare(std::string_view build = "builds/neutral.json")
{
    CharacterAssets assets;
    REQUIRE(TryLoadCharacter(LUDUS_CHARACTER_ASSETS, build, assets) == true);
    CharacterMotion motion;
    REQUIRE(motion.TryPrepare(ludus::foundation::Move(assets)) == true);
    return motion;
}
/// Tick until a state's blend completes.
void Settle(CharacterMotion& inoutMotion, const CharacterInput& input, CharacterState expected)
{
    constexpr uint32 LIMIT = 180;
    for (uint32 tick = 0; tick < LIMIT; ++tick)
    {
        REQUIRE(inoutMotion.TryTick(input) == true);
        if (inoutMotion.GetReport().State == expected && inoutMotion.GetReport().StateWeight >= 1)
        {
            return;
        }
    }
    FAIL("State " << static_cast<uint32>(expected) << " was not reached");
}
} // namespace

TEST_CASE("Deferred presentation keeps a same-tick palette and invalidates history only across a gap",
          "[character-demo]")
{
    CharacterMotion motion;
    REQUIRE(motion.TryPresent() == false);
    motion = Prepare();
    const CharacterInput walk{ .IsMoving = true };
    REQUIRE(motion.TryTick(walk, false) == true);
    CHECK(motion.GetPalette(0).IsEmpty() == true);
    REQUIRE(motion.TryPresent() == true);
    CHECK(motion.GetPalette(0).IsEmpty() == false);
    REQUIRE(motion.TryTick(walk) == true);
    CHECK(motion.GetReport().LastSkippedTick == 0);
    REQUIRE(motion.TryTick(walk, false) == true);
    const uint64 hiddenTick = motion.GetReport().Tick;
    REQUIRE(motion.TryTick(walk) == true);
    CHECK(motion.GetReport().LastSkippedTick == hiddenTick);
    REQUIRE(motion.TryTick(walk) == true);
    CHECK(motion.GetReport().LastSkippedTick == hiddenTick);
    CHECK(motion.GetPalette(0).IsEmpty() == false);
}

TEST_CASE("The scripted character keeps its feet, hands and palettes on every build", "[character-demo]")
{
    const std::string_view build = GENERATE("builds/neutral.json", "builds/tall.json", "builds/short.json");
    CAPTURE(build);
    CharacterMotion motion = Prepare(build);
    float32 worstAnchor = 0;
    float32 worstAuthored = 0;
    float32 worstGrip = 0;
    float32 worstGripBefore = 0;
    uint32 plantedTicks = 0;
    StaticArray<bool, STATE_COUNT> visited{};
    StaticArray<bool, FOOT_COUNT> isOutOfReach{};
    for (uint64 tick = 0; tick < SCRIPT_TICKS; ++tick)
    {
        REQUIRE(motion.TryTick(GetScriptedInput(tick)) == true);
        const CharacterReport& report = motion.GetReport();
        visited[static_cast<usize>(report.State)] = true;
        worstGrip = math::Max(worstGrip, report.SupportHandError);
        worstGripBefore = math::Max(worstGripBefore, report.SupportHandBefore);
        for (usize i = 0; i < FOOT_COUNT; ++i)
        {
            const FootReport& foot = report.Feet[i];
            // A leg out of reach lets its foot go on the next tick.
            CHECK((isOutOfReach[i] == true && foot.Phase == ContactPhase::Planted) == false);
            isOutOfReach[i] = foot.Result == SolveResult::Unreachable;
            if (foot.Phase == ContactPhase::Planted && isOutOfReach[i] == false)
            {
                ++plantedTicks;
                worstAnchor = math::Max(worstAnchor, foot.AnchorError);
                worstAuthored = math::Max(worstAuthored, foot.AuthoredSlip);
            }
        }
        for (usize level = 0; level < motion.GetRig().Levels.GetSize(); ++level)
        {
            for (const math::Affine3& entry : motion.GetPalette(level))
            {
                REQUIRE(math::IsFinite(entry) == true);
            }
        }
    }
    INFO("anchor " << worstAnchor << " authored slip " << worstAuthored << " grip " << worstGrip << " before "
                   << worstGripBefore << " planted " << plantedTicks);
    CHECK(worstGrip < GRIP_METRES);
    CHECK(worstAnchor < ANCHOR_METRES);
    // Turning and blending slide the uncorrected clips well past the solved error, so the constraints do real work.
    CHECK(worstAuthored > worstAnchor * 2);
    CHECK(worstGripBefore > GRIP_METRES * 2);
    CHECK(plantedTicks > SCRIPT_TICKS / 2);
    CHECK(visited[static_cast<usize>(CharacterState::IdleCarry)] == true);
    CHECK(visited[static_cast<usize>(CharacterState::WalkCarry)] == true);
    CHECK((visited[static_cast<usize>(CharacterState::RunCarry)] == true ||
           visited[static_cast<usize>(CharacterState::RunLateCarry)] == true) == true);
    CHECK(visited[static_cast<usize>(CharacterState::WalkAim)] == true);
    CHECK(visited[static_cast<usize>(CharacterState::IdleAim)] == true);
}

TEST_CASE("The upper body aims while the legs keep walking", "[character-demo]")
{
    CharacterMotion walking = Prepare();
    CharacterMotion aiming = Prepare();
    Settle(walking, { .IsMoving = true }, CharacterState::WalkCarry);
    Settle(aiming, { .IsMoving = true }, CharacterState::WalkCarry);
    // Same tick count, so both walks share a phase; only the hold differs from here.
    REQUIRE(walking.GetReport().Tick == aiming.GetReport().Tick);
    constexpr uint32 BLEND_TICKS = 30;
    for (uint32 tick = 0; tick < BLEND_TICKS; ++tick)
    {
        REQUIRE(walking.TryTick({ .IsMoving = true }) == true);
        REQUIRE(aiming.TryTick({ .IsMoving = true, .ShouldAim = true }) == true);
    }
    REQUIRE(aiming.GetReport().State == CharacterState::WalkAim);
    REQUIRE(aiming.GetReport().StateWeight == 1);
    uint32 hip = 0;
    uint32 hand = 0;
    constexpr uint64 LEFT_HIP_ID = 14;
    constexpr uint64 RIGHT_WRIST_ID = 12;
    REQUIRE(walking.GetRig().Skeleton.TryFindJointIndex(LEFT_HIP_ID, hip) ==
            ludus::animation::AnimationStatus::Success);
    REQUIRE(walking.GetRig().Skeleton.TryFindJointIndex(RIGHT_WRIST_ID, hand) ==
            ludus::animation::AnimationStatus::Success);
    const float32 hipDistance =
        math::Length(walking.GetJoints()[hip].Translation - aiming.GetJoints()[hip].Translation);
    const float32 handDistance =
        math::Length(walking.GetJoints()[hand].Translation - aiming.GetJoints()[hand].Translation);
    constexpr float32 RAISED_METRES = 0.1F;
    constexpr float32 HIP_METRES = 1e-4F;
    CHECK(handDistance > RAISED_METRES);
    CHECK(hipDistance < HIP_METRES);
    CHECK(math::Abs(walking.GetReport().Speed - aiming.GetReport().Speed) < HIP_METRES);
}

TEST_CASE("A pulse recoils once and settles", "[character-demo]")
{
    CharacterMotion motion = Prepare();
    REQUIRE(motion.TryTick({ .ShouldFire = true }) == true);
    // Lowered: the trigger does nothing.
    CHECK(motion.GetReport().Recoil == 0);
    Settle(motion, { .ShouldAim = true }, CharacterState::IdleAim);
    const math::Affine3 before = motion.GetToolToWorld();
    REQUIRE(motion.TryTick({ .ShouldAim = true, .ShouldFire = true }) == true);
    float32 peak = motion.GetReport().Recoil;
    float32 travel = 0;
    constexpr uint32 SETTLE_TICKS = 60;
    for (uint32 tick = 0; tick < SETTLE_TICKS; ++tick)
    {
        REQUIRE(motion.TryTick({ .ShouldAim = true }) == true);
        peak = math::Max(peak, motion.GetReport().Recoil);
        travel = math::Max(travel, math::Length(motion.GetToolToWorld().Translation - before.Translation));
        // The support hand follows the recoiling tool.
        CHECK(motion.GetReport().SupportHandError < GRIP_METRES);
    }
    constexpr float32 MINIMUM_PEAK = 0.9F;
    constexpr float32 MAXIMUM_PEAK = 1.01F;
    constexpr float32 VISIBLE_METRES = 0.01F;
    constexpr float32 SETTLED = 1e-3F;
    CHECK(peak > MINIMUM_PEAK);
    CHECK(peak < MAXIMUM_PEAK);
    CHECK(travel > VISIBLE_METRES);
    CHECK(math::Abs(motion.GetReport().Recoil) < SETTLED);
}

TEST_CASE("The same input replays the same pose", "[character-demo]")
{
    CharacterMotion first = Prepare();
    CharacterMotion second = Prepare();
    for (uint64 tick = 0; tick < SCRIPT_TICKS; ++tick)
    {
        REQUIRE(first.TryTick(GetScriptedInput(tick)) == true);
        REQUIRE(second.TryTick(GetScriptedInput(tick)) == true);
    }
    for (usize i = 0; i < first.GetJoints().GetSize(); ++i)
    {
        REQUIRE(first.GetJoints()[i] == second.GetJoints()[i]);
    }
    CHECK(first.GetMeshToWorld() == second.GetMeshToWorld());
    CHECK(first.GetToolToWorld() == second.GetToolToWorld());
}
