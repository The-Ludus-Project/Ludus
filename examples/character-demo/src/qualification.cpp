// #1182. Thanks to Chenney and Forsyth, “View-Dependent Culling of Dynamic Systems
// in Virtual Environments”, I3D 1997. Test timely entry separately from pose consistency.
// https://pages.cs.wisc.edu/~schenney/research/culling/i3d.pdf
#include "qualification.h"
#include "character_script.h"

#include <ludus/foundation/logging/log_system.hpp>

namespace ludus::character_demo::qualification
{
namespace
{
constexpr std::string_view BUILD = "builds/neutral.json";
constexpr usize WALK = static_cast<usize>(Motion::Walk);
constexpr usize REPLAY = 120;
constexpr usize TURN_AWAY = 20;
constexpr usize LOOK_BACK = 40;
constexpr usize MARKER = 15;
constexpr usize RADIUS = 1;
constexpr usize STORM_INTERVAL = 3;
constexpr float64 MARKER_SECONDS = (MARKER - 0.5) * TICK_SECONDS;
constexpr AnimationStatus OK = AnimationStatus::Success;

bool TryPrepareWalk(CharacterMotion& outMotion) noexcept
{
    CharacterAssets assets;
    if (TryLoadCharacter(LUDUS_CHARACTER_ASSETS, BUILD, assets) == false)
    {
        return false;
    }
    // The shipped walk has contact intervals but no events. Preserve the samples and trajectory.
    const animation::Clip& walk = assets.Clips[WALK];
    Array<animation::RootTransform> roots;
    if (roots.TryResize(walk.GetSampleCount()) == false)
    {
        return false;
    }
    for (uint32 i = 0; i < walk.GetSampleCount(); ++i)
    {
        if (animation::TrySampleClipRoot(walk, i / walk.GetSampleRateHertz(), roots[i]) != OK)
        {
            return false;
        }
    }
    const animation::ClipEventRecord marker{ .EventId = 1, .TimeSeconds = MARKER_SECONDS };
    const animation::ClipPackage package
    {
        .Identity = walk.GetIdentity(),
        .DurationSeconds = walk.GetDurationSeconds(),
        .SampleRateHertz = walk.GetSampleRateHertz(),
        .SampleCount = walk.GetSampleCount(),
        .WrapMode = walk.GetWrapMode(),
        .TrackJointIds = walk.GetTrackJointIds(),
        .Samples = walk.GetSamples(),
        .Events = {&marker, 1},
        .RootMode = walk.GetRootMode(),
        .RootSamples = roots,
        .RootEnd = walk.GetRootEnd(),
        .RootReferenceOffset = walk.GetRootReferenceOffset(),
    };
    animation::Clip marked;
    if (animation::TryPrepareClip(package, assets.Rig.Skeleton, {}, marked) != OK)
    {
        return false;
    }
    assets.Clips[WALK] = foundation::Move(marked);
    return outMotion.TryPrepare(foundation::Move(assets));
}

bool AreEqual(BorrowedView<const math::Affine3> left, BorrowedView<const math::Affine3> right) noexcept
{
    if (left.GetSize() != right.GetSize() || left.IsEmpty() == true)
    {
        return false;
    }
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

bool Matches(const CharacterMotion& full, const CharacterMotion& candidate, bool isVisible) noexcept
{
    const CharacterReport& expected = full.GetReport();
    const CharacterReport& actual = candidate.GetReport();
    const animation::PoseTrace trace = full.GetTrace();
    const animation::PoseTrace replay = candidate.GetTrace();
    if (expected.Tick != actual.Tick || expected.State != actual.State || expected.StateWeight != actual.StateWeight ||
        expected.Speed != actual.Speed || expected.SupportHandError != actual.SupportHandError ||
        expected.Recoil != actual.Recoil || full.GetMeshToWorld() != candidate.GetMeshToWorld() ||
        full.GetToolToWorld() != candidate.GetToolToWorld() ||
        AreEqual(full.GetJoints(), candidate.GetJoints()) == false || trace.TransitionId != replay.TransitionId ||
        trace.Events.GetSize() != replay.Events.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < trace.Events.GetSize(); ++i)
    {
        if (IsSameEvent(trace.Events[i], replay.Events[i]) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < FOOT_COUNT; ++i)
    {
        const FootReport& left = expected.Feet[i];
        const FootReport& right = actual.Feet[i];
        if (left.Phase != right.Phase || left.Support != right.Support || left.Result != right.Result ||
            left.AnchorError != right.AnchorError || left.AuthoredSlip != right.AuthoredSlip)
        {
            return false;
        }
    }
    for (usize level = 0; level < full.GetRig().Levels.GetSize(); ++level)
    {
        if (isVisible == true ? AreEqual(full.GetPalette(level), candidate.GetPalette(level)) == false
                              : candidate.GetPalette(level).IsEmpty() == false)
        {
            return false;
        }
    }
    return true;
}

struct ReplayTimes final
{
    Samples Full;
    Samples Hidden;
    Samples Recovery;
};

bool TryReveal(usize reveal, ReplayTimes& inoutTimes) noexcept
{
    CharacterMotion full;
    CharacterMotion candidate;
    if (TryPrepareWalk(full) == false || TryPrepareWalk(candidate) == false)
    {
        return false;
    }
    constexpr CharacterInput INPUT{ .IsMoving = true };
    // Locate the plane in an independent untimed pass. Hold it fixed during the whole replay.
    CharacterMotion path;
    if (TryPrepareWalk(path) == false)
    {
        return false;
    }
    float32 lastPosition = 0;
    for (usize tick = 1; tick <= reveal; ++tick)
    {
        lastPosition = path.GetMeshToWorld().Translation.Z;
        if (path.TryTick(INPUT) == false)
        {
            return false;
        }
    }
    const float32 boundary = (lastPosition + path.GetMeshToWorld().Translation.Z) * 0.5F;
    const Memory before;
    usize events = 0;
    usize lastVisible = 0;
    usize resets = 0;
    for (usize tick = 1; tick <= REPLAY; ++tick)
    {
        const float32 previous = full.GetMeshToWorld().Translation.Z;
        const uint64 start = Now().Nanoseconds;
        if (full.TryTick(INPUT) == false)
        {
            return false;
        }
        const uint64 end = Now().Nanoseconds;
        const uint64 deferred = Now().Nanoseconds;
        if (candidate.TryTick(INPUT, false) == false || candidate.GetPalette(0).IsEmpty() == false)
        {
            return false;
        }
        const bool isVisible =
            tick < TURN_AWAY || (tick >= LOOK_BACK && candidate.GetMeshToWorld().Translation.Z >= boundary);
        if (isVisible == true && candidate.TryPresent() == false)
        {
            return false;
        }
        const uint64 elapsed = Now().Nanoseconds - deferred;
        if (Matches(full, candidate, isVisible) == false || isVisible != (tick < TURN_AWAY || tick >= reveal))
        {
            return false;
        }
        if (isVisible == false)
        {
            inoutTimes.Full.Add(end - start);
            inoutTimes.Hidden.Add(elapsed);
        }
        else
        {
            const bool shouldReset = lastVisible + 1 < candidate.GetReport().LastSkippedTick;
            if (shouldReset != (lastVisible + 1 != tick))
            {
                return false;
            }
            if (shouldReset == true)
            {
                // Tick one follows the initial presentation in TryPrepare.
                if (tick != reveal || previous >= boundary ||
                    full.GetReport().Feet[0].Phase != animation::ContactPhase::Planted)
                {
                    return false;
                }
                inoutTimes.Recovery.Add(elapsed);
                ++resets;
            }
            lastVisible = tick;
        }
        if (full.GetTrace().Events.IsEmpty() == false)
        {
            if (tick != MARKER && tick != MARKER + TICK_RATE_HERTZ)
            {
                return false;
            }
            ++events;
        }
    }
    const bool isStable = before.IsUnchanged();
    LUDUS_LOG_INFO(LOG,
                   "walk reveal={} boundary_m={} prior_tick={} reset_count={} markers={}",
                   reveal,
                   boundary,
                   TURN_AWAY - 1,
                   resets,
                   events);
    return events == 2 && resets == 1 && isStable == true;
}

// Translation-only feasibility check. Thanks to David Bollo, “Inertialization”, GDC 2018.
// https://media.gdcvault.com/gdc2018/presentations/bollo_david_inertialization_high_performance.pdf
// Use parent-local pelvis samples before any IK. Velocities are displacements per fixed tick.
struct TranslationHistory final
{
    math::Vector3 Previous{};
    math::Vector3 Current{};
    math::Vector3 Offset{};
    math::Vector3 Velocity{};
    static constexpr usize DURATION = 12;
    usize Age = DURATION;

    void Advance(math::Vector3 target, math::Vector3 priorTarget, bool shouldSwitch) noexcept
    {
        if (shouldSwitch == true)
        {
            Offset = Current - priorTarget;
            Velocity = (Current - Previous) - (target - priorTarget);
            Age = 0;
        }
        Previous = Current;
        Current = target;
        if (Age < DURATION)
        {
            ++Age;
            const float32 t = static_cast<float32>(Age) / DURATION;
            const float32 remaining = 1 - t;
            // Cubic Hermite offset with zero value and slope at the end.
            Current = target + (Offset * (1 + 2 * t) + Velocity * static_cast<float32>(Age)) * (remaining * remaining);
        }
    }
};

bool TryTransitions(const CharacterAssets& assets) noexcept
{
    animation::LocalPose local;
    if (animation::TryPrepareLocalPose(assets.Rig.Skeleton, local) != OK)
    {
        return false;
    }
    constexpr usize IDLE = static_cast<usize>(Motion::Idle);
    constexpr usize SWITCH = 5;
    constexpr usize LAST_SWITCH = 35;
    constexpr float32 MAX_ERROR_METRES = 0.1F;
    TranslationHistory history;
    math::Vector3 linear{};
    math::Vector3 origin{};
    Samples decay;
    Samples fade;
    float32 maximum = 0;
    const Memory before;
    for (usize frame = 0; frame < MAX_SAMPLES; ++frame)
    {
        const usize tick = frame % TICK_RATE_HERTZ;
        const usize phase = math::Min(tick, LAST_SWITCH) / SWITCH;
        const bool shouldSwitch = tick != 0 && tick <= LAST_SWITCH && tick % SWITCH == 0;
        const animation::Clip& destination = assets.Clips[phase % 2 == 0 ? IDLE : WALK];
        const float64 seconds = static_cast<float64>(tick) * TICK_SECONDS;
        if (animation::TrySampleClip(destination, seconds, local) != OK)
        {
            return false;
        }
        const math::Vector3 target = local.GetJoints()[0].Translation;
        if (tick == 0)
        {
            // An absolute seek discards all previous motion.
            history = { .Previous = target, .Current = target };
            linear = target;
            origin = target;
        }
        const uint64 start = Now().Nanoseconds;
        math::Vector3 previousTarget{};
        if (shouldSwitch == true)
        {
            if (animation::TrySampleClip(destination, seconds - TICK_SECONDS, local) != OK)
            {
                return false;
            }
            previousTarget = local.GetJoints()[0].Translation;
        }
        history.Advance(target, previousTarget, shouldSwitch);
        const uint64 end = Now().Nanoseconds;
        if (shouldSwitch == true)
        {
            origin = linear;
        }
        const float32 weight = static_cast<float32>(history.Age) / TranslationHistory::DURATION;
        linear = origin * (1 - weight) + target * weight;
        fade.Add(Now().Nanoseconds - end);
        decay.Add(end - start);
        if (math::IsFinite(history.Current) == false ||
            (history.Age == TranslationHistory::DURATION && history.Current != target))
        {
            return false;
        }
        maximum = math::Max(maximum, math::Length(history.Current - linear));
    }
    const bool isStable = before.IsUnchanged();
    LUDUS_LOG_INFO(LOG,
                   "pelvis max_delta_m={} fade_ns={} decay_ns={} history_bytes={}",
                   maximum,
                   fade.GetTail(),
                   decay.GetTail(),
                   sizeof(history));
    return isStable == true && maximum > 0 && maximum < MAX_ERROR_METRES;
}

bool TryPreview() noexcept
{
    CharacterAssets assets;
    CharacterAssets copy;
    CharacterMotion app;
    EditSampler preview;
    constexpr AnimationEdit EDIT{ .IsWalking = true, .CarryWeight = 0.5 };
    if (TryLoadCharacter(LUDUS_CHARACTER_ASSETS, BUILD, assets) == false ||
        TryLoadCharacter(LUDUS_CHARACTER_ASSETS, BUILD, copy) == false ||
        app.TryPrepare(foundation::Move(copy)) == false || app.TryPlayEdit(EDIT) == false ||
        preview.TryPrepare(assets) == false || preview.Configure(assets, EDIT).ErrorOrNull != nullptr)
    {
        return false;
    }
    const animation::SkinBinding& binding = assets.Rig.Levels[0].Binding;
    Array<math::Affine3> scalar;
    Array<math::Affine3> blocks;
    if (scalar.TryResize(binding.GetPaletteSize()) == false || blocks.TryResize(binding.GetPaletteSize()) == false)
    {
        return false;
    }
    Samples seek;
    Samples sample;
    Samples baseline;
    Samples staged;
    Samples matching;
    Samples hidden;
    Samples recovery;
    constexpr usize REVEAL = MARKER + TICK_RATE_HERTZ;
    const Memory before;
    for (usize tick = 0; tick < MAX_SAMPLES; ++tick)
    {
        const float64 seconds = static_cast<float64>(tick % REPLAY) * TICK_SECONDS;
        EditSample actual;
        EditSample expected;
        const uint64 start = Now().Nanoseconds;
        if (app.TrySeekEdit(seconds, expected) == false)
        {
            return false;
        }
        const uint64 input = Now().Nanoseconds;
        if (preview.TrySample(assets, seconds, actual) == false)
        {
            return false;
        }
        const uint64 posed = Now().Nanoseconds;
        if (animation::TryComputeSkinningPalette(binding, preview.GetPose(), scalar) != OK)
        {
            return false;
        }
        const uint64 ready = Now().Nanoseconds;
        if (TryBuildBlocks(binding, preview.GetPose(), blocks) == false)
        {
            return false;
        }
        staged.Add(Now().Nanoseconds - ready);
        seek.Add(input - start);
        sample.Add(posed - input);
        baseline.Add(ready - posed);
        matching.Add(ready - input);
        if (actual.MeshToWorld != expected.MeshToWorld || actual.WristWorld != expected.WristWorld ||
            actual.SoleWorld != expected.SoleWorld ||
            AreEqual(preview.GetPose().GetJoints(), app.GetJoints()) == false ||
            AreEqual(scalar, app.GetPalette(0)) == false || AreEqual(blocks, scalar) == false)
        {
            return false;
        }
        // Replay the same exact seek with deferred palettes. An edit seek always runs the full
        // modifier solve, and the first visible frame must match the independently sampled take.
        const usize phase = tick % REPLAY;
        const bool isVisible = phase < TURN_AWAY || phase >= REVEAL;
        const uint64 deferred = Now().Nanoseconds;
        if (app.TrySeekEdit(seconds, expected, isVisible) == false)
        {
            return false;
        }
        const uint64 elapsed = Now().Nanoseconds - deferred;
        if (isVisible == false)
        {
            if (app.GetPalette(0).IsEmpty() == false)
            {
                return false;
            }
            hidden.Add(elapsed);
        }
        else if (phase == REVEAL)
        {
            if (AreEqual(scalar, app.GetPalette(0)) == false)
            {
                return false;
            }
            recovery.Add(elapsed);
        }
    }
    const bool isStable = before.IsUnchanged();
    LUDUS_LOG_INFO(LOG,
                   "edit input_to_palette_ns={} hidden_ns={} recovery_ns={}",
                   matching.GetTail(),
                   hidden.GetTail(),
                   recovery.GetTail());
    LUDUS_LOG_INFO(LOG,
                   "edit joints={} app_ns={} preview_sample_ns={} palette_ns={} block_ns={}",
                   binding.GetPaletteSize(),
                   seek.GetTail(),
                   sample.GetTail(),
                   baseline.GetTail(),
                   staged.GetTail());
    return isStable == true && TryTransitions(assets) == true;
}

bool TryReplay() noexcept
{
    ReplayTimes times;
    constexpr usize CROSSING = TICK_RATE_HERTZ + MARKER;
    for (usize reveal = CROSSING - RADIUS; reveal <= CROSSING + RADIUS; ++reveal)
    {
        if (TryReveal(reveal, times) == false)
        {
            return false;
        }
    }
    LUDUS_LOG_INFO(LOG,
                   "walk skipped={} full_ns={} hidden_ns={} recovery_ns={}",
                   times.Hidden.Count,
                   times.Full.GetTail(),
                   times.Hidden.GetTail(),
                   times.Recovery.GetTail());
    CharacterMotion full;
    CharacterMotion candidate;
    if (TryPrepareWalk(full) == false || TryPrepareWalk(candidate) == false)
    {
        return false;
    }
    const Memory before;
    usize transitions = 0;
    for (usize tick = 0; tick < MAX_SAMPLES; ++tick)
    {
        CharacterInput input = GetScriptedInput(tick);
        input.ShouldAim = (tick / STORM_INTERVAL) % 2 == 0;
        const bool isVisible = tick % STORM_INTERVAL == 0;
        if (full.TryTick(input) == false || candidate.TryTick(input, isVisible) == false ||
            Matches(full, candidate, isVisible) == false)
        {
            return false;
        }
        transitions += full.GetTrace().TransitionId == 0 ? 0 : 1;
    }
    const bool isStable = before.IsUnchanged();
    LUDUS_LOG_INFO(LOG, "interrupted script transitions={}", transitions);
    return transitions >= REPLAY && isStable == true;
}
} // namespace
} // namespace ludus::character_demo::qualification

int main()
{
    using namespace ludus::character_demo::qualification;
    using ludus::foundation::uint32;
    ludus::foundation::logging::LogConfig config;
    config.EnableConsole = true;
    config.EnableFile = false;
    ludus::foundation::logging::LogSystem::Initialize(config);
    const bool hasReplay = TryReplay();
    const bool hasPreview = TryPreview();
    const bool hasRanges = TryQualifyRanges();
    if (hasReplay == false || hasPreview == false || hasRanges == false)
    {
        LUDUS_LOG_ERROR(LOG,
                        "A6 parity or allocation check failed. Inspect walk={}, edit={}, ranges={} (1 means pass).",
                        static_cast<uint32>(hasReplay),
                        static_cast<uint32>(hasPreview),
                        static_cast<uint32>(hasRanges));
    }
    ludus::foundation::logging::LogSystem::Shutdown();
    return hasReplay == true && hasPreview == true && hasRanges == true ? 0 : 1;
}
