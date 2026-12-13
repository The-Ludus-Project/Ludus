#include "internal/room_cues.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::world_demo
{
namespace
{
// Thanks to Nair et al., "NavStick: Making Video Games Blind-Accessible via the Ability to Look Around"
// (UIST 2021, Fig. 2 and empty slices,
// https://sam-silverman.com/assets/pdf/Nair-NavstickMakingVideo.pdf). This demo tests four
// discrete sectors and closed sight segments against authored boxes, without steering.
constexpr float32 RANGE_METRES = 10;

bool ClipAxis(float32 origin,
              float32 delta,
              float32 center,
              float32 extent,
              float32& inoutNear,
              float32& inoutFar) noexcept
{
    if (delta == 0)
    {
        return math::Abs(origin - center) <= extent;
    }
    const float32 first = (center - extent - origin) / delta;
    const float32 last = (center + extent - origin) / delta;
    const float32 enter = delta > 0 ? first : last;
    const float32 leave = delta > 0 ? last : first;
    inoutNear = enter > inoutNear ? enter : inoutNear;
    inoutFar = leave < inoutFar ? leave : inoutFar;
    return inoutNear <= inoutFar;
}

bool IsVisible(const Level& level, Vec2 origin, Vec2 delta, const Name& target) noexcept
{
    for (usize i = 0; i < level.CollisionCount; ++i)
    {
        const Box& box = level.Collision[i];
        float32 entry = 0;
        float32 leave = 1;
        if (box.Id == target)
        {
            continue;
        }
        if (ClipAxis(origin.X, delta.X, box.Center.X, box.HalfExtent.X, entry, leave) == true &&
            ClipAxis(origin.Y, delta.Y, box.Center.Y, box.HalfExtent.Y, entry, leave) == true)
        {
            return false;
        }
    }
    return true;
}

CueRequest GetBearing(Vec2 delta) noexcept
{
    if (math::Abs(delta.X) >= math::Abs(delta.Y))
    {
        return delta.X > 0 ? CueRequest::East : CueRequest::West;
    }
    return delta.Y > 0 ? CueRequest::North : CueRequest::South;
}
} // namespace

std::string_view GetBearingName(CueRequest direction) noexcept
{
    switch (direction)
    {
        case CueRequest::North:
            return "north";
        case CueRequest::East:
            return "east";
        case CueRequest::South:
            return "south";
        case CueRequest::West:
            return "west";
        default:
            return {};
    }
}

// Thanks to Nair et al., "Surveyor: Facilitating Discovery Within Video Games for Blind and Low Vision Players"
// (CHI 2024, §§4.1, 7.1–7.2 and 8,
// https://arxiv.org/html/2403.10512v1). Compare a player-directed query with an
// ordered list over exactly the same authored set, here in a planar room.
RoomAnswer QueryRoom(const GameWorld& world, CueRequest request) noexcept
{
    RoomAnswer answer{ .World = world.Registry().GetWorld(), .Tick = world.GetTick() };
    const Level& level = world.GetLevel();
    const Transform* playerOrNull = nullptr;
    const Recipe* exitOrNull = nullptr;
    for (usize i = 0; i < level.EntityCount; ++i)
    {
        const Recipe& entity = level.Entities[i];
        if (entity.Type == Kind::Player)
        {
            playerOrNull = world.Transforms().Find(world.FindAuthored(entity.Id.View()));
        }
        if (entity.Type == Kind::Exit && entity.Id.View() == "exit-a")
        {
            exitOrNull = &entity;
        }
    }
    if (playerOrNull == nullptr)
    {
        return answer;
    }
    const Vec2 origin = playerOrNull->Current;
    answer.OriginWorld = origin;
    const auto consider = [&](Landmark object, const Name& id, Vec2 positionWorld) noexcept {
        const Vec2 delta{positionWorld.X - origin.X, positionWorld.Y - origin.Y};
        const float32 squared = delta.X * delta.X + delta.Y * delta.Y;
        const CueRequest direction = GetBearing(delta);
        if (squared == 0 || squared > RANGE_METRES * RANGE_METRES ||
            (request != CueRequest::List && direction != request) || IsVisible(level, origin, delta, id) == false)
        {
            return;
        }
        const RoomLabel label{id, object, direction, squared};
        if (request == CueRequest::List || answer.Count == 0)
        {
            answer.Labels[answer.Count++] = label;
        }
        else if (squared < answer.Labels[0].DistanceSquared)
        {
            answer.Labels[0] = label;
        }
    };
    if (exitOrNull != nullptr)
    {
        const Transform* transformOrNull = world.Transforms().Find(world.FindAuthored(exitOrNull->Id.View()));
        if (transformOrNull != nullptr)
        {
            consider(Landmark::Exit, exitOrNull->Id, transformOrNull->Current);
        }
    }
    for (usize i = 0; i < level.CollisionCount; ++i)
    {
        const Box& box = level.Collision[i];
        if (box.Id.View() == "post")
        {
            consider(Landmark::Post, box.Id, box.Center);
            break;
        }
    }
    return answer;
}
} // namespace ludus::world_demo
