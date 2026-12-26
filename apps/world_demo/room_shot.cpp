#include "internal/room_shot.h"
#include "internal/world.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>

namespace ludus::world_demo
{
namespace
{
using namespace gameplay::sequencer;
// Local roles, resolved against the active player and the main camera output on every extraction.
constexpr uint64 PLAYER_BINDING = 1;
constexpr uint64 CAMERA_BINDING = 2;
constexpr uint64 CUT_TICK = 2 * TICKS_PER_SECOND;
constexpr uint64 END_TICK = 2 * CUT_TICK;
constexpr usize CAMERA_KEYS = 2;
constexpr usize PLAYER_KEYS = 3;
constexpr float32 START_X = -6;
constexpr float32 TURN_X = -2;
constexpr float32 PATH_Y = 1;
constexpr float32 WIDE_SPAN = 14;
constexpr float32 DETAIL_SPAN = 6;
constexpr float64 DETAIL_X = static_cast<float64>(START_X + TURN_X) * 0.5;
} // namespace

SequenceStatus RoomShot::Prepare() noexcept
{
    // Keep the wide view until the exact turnaround, then cut to the return trip.
    constexpr SequenceInterpolation STEP = SequenceInterpolation::Step;
    const StaticArray<SequencePositionKey, CAMERA_KEYS> positions{{
        {0, {0, 0, 1}, STEP},
        {CUT_TICK, {DETAIL_X, static_cast<float64>(PATH_Y), 1}, STEP},
    }};
    const StaticArray<SequenceLensKey, CAMERA_KEYS> lenses{{
        {0, { .VerticalSpan = WIDE_SPAN }, STEP},
        {CUT_TICK, { .VerticalSpan = DETAIL_SPAN, .MinimumVisibleWidth = DETAIL_SPAN }, STEP},
    }};
    const StaticArray<SequenceVectorKey, PLAYER_KEYS> translations{{
        {0, {START_X, PATH_Y, 0}},
        {CUT_TICK, {TURN_X, PATH_Y, 0}},
        {END_TICK, {START_X, PATH_Y, 0}},
    }};
    const SequenceCameraTrack camera{ .BindingId = CAMERA_BINDING, .PositionKeys = positions, .LensKeys = lenses };
    const SequenceObjectTrack player{ .BindingId = PLAYER_BINDING, .TranslationKeys = translations };
    return TryPrepareSequence({ .Objects = {&player, 1}, .Cameras = {&camera, 1} }, {}, mSequence);
}

SequenceTime RoomShot::GetPlayhead(uint64 completedTicks, const TickDriver& driver) noexcept
{
    constexpr uint32 PHASE_UNITS = gameplay::world::PHASE_UNITS_PER_TICK;
    return {completedTicks, static_cast<uint32>(driver.GetTickPhase()), PHASE_UNITS};
}

bool RoomShot::Extract(const GameWorld& world,
                       const TickDriver& driver,
                       uint64 presentationSequence,
                       SequenceTime playhead,
                       gameplay::camera::CameraDirector& inoutDirector,
                       RenderFrame& outFrame) const noexcept
{
    if (playhead.Numerator >= playhead.Denominator)
    {
        return false;
    }
    if (playhead.Tick >= END_TICK)
    {
        return world.ExtractPresentation(driver, presentationSequence, false, inoutDirector, outFrame);
    }
    gameplay::camera::CameraSample camera;
    SequenceObjectSample player;
    if (TryEvaluateSequenceCamera(mSequence, CAMERA_BINDING, playhead, camera) != SequenceStatus::Success ||
        TryEvaluateSequenceObject(mSequence, PLAYER_BINDING, playhead, player) != SequenceStatus::Success)
    {
        return false;
    }
    // The player is a root. Only its XY translation is keyed; retain its visual and draw-order depth.
    const foundation::math::Vector3& positionWorld = player.TransformLocal.Translation;
    const RoomShotSample sample
    {
        .Camera = { .Pose = camera.Pose, .Lens = camera.Lens, .Revision = camera.DefinitionRevision },
        .PlayerPositionWorld = {positionWorld.X, positionWorld.Y},
    };
    return world.ExtractPresentation(driver, presentationSequence, false, inoutDirector, outFrame, &sample);
}
} // namespace ludus::world_demo
