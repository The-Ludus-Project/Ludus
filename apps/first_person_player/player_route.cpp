#include "player_route.h"

#include "player_world.h"
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::first_person
{
using namespace foundation;
using parsing::JsonValue;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_ROUTE, "WorldRoute");
namespace format = content::scene_format;
constexpr usize MAX_ROUTE_BYTES = usize{64} * 1024;
constexpr usize MAX_ROUTE_ENTRIES = 128;
constexpr uint64 ROUTE_VERSION = 1;

bool ReadIdentity(JsonValue source, std::string_view& outIdentity) noexcept
{
    return source.String(outIdentity) == true && outIdentity.empty() == false &&
           outIdentity.size() <= format::MAX_PLAYABLE_SPAWN_KEY_BYTES &&
           outIdentity.find('\0') == std::string_view::npos;
}

bool ReadOpacitySamples(JsonValue samples, float64 endpoint, Array<float32>& outSamples) noexcept
{
    if (samples.Array() == false || samples.Count() == 0)
    {
        return false;
    }
    float64 opacity = 0;
    for (usize i = 0; i < samples.Count(); ++i)
    {
        if (samples.At(i).Number(opacity) == false || math::IsFinite(opacity) == false || opacity < 0 || opacity > 1 ||
            outSamples.TryAdd(static_cast<float32>(opacity)) == false)
        {
            return false;
        }
    }
    return opacity == endpoint;
}

bool ReadRegion(JsonValue row, math::Vector3d& outCentreWorld, float64& outReachMetres) noexcept
{
    constexpr usize COORDINATE_COUNT = 3;
    const JsonValue centre = row.Get("position");
    return centre.Array() == true && centre.Count() == COORDINATE_COUNT &&
           centre.At(0).Number(outCentreWorld.X) == true && centre.At(1).Number(outCentreWorld.Y) == true &&
           centre.At(2).Number(outCentreWorld.Z) == true && math::IsFinite(outCentreWorld) == true &&
           row.Get("reach").Number(outReachMetres) == true && math::IsFinite(outReachMetres) == true &&
           outReachMetres > 0 && outReachMetres <= static_cast<float64>(format::MAX_PLAYABLE_INTERACT_REACH_METRES) &&
           // Compare the decimal lower endpoint at the same precision as the cooked reach limit.
           static_cast<float32>(outReachMetres) >= format::MIN_PLAYABLE_INTERACT_REACH_METRES;
}

bool ReadDoorway(JsonValue row, WorldDoorway& outDoorway) noexcept
{
    const JsonValue fade = row.Get("fade");
    const bool isValid = fade.Valid() == false
                             ? row.Fields({"from", "to", "spawn", "position", "reach"})
                             : row.Fields({"from", "to", "spawn", "position", "reach", "fade"}) == true &&
                                   fade.Fields({"out", "in"}) == true &&
                                   ReadOpacitySamples(fade.Get("out"), 1, outDoorway.FadeOut) == true &&
                                   ReadOpacitySamples(fade.Get("in"), 0, outDoorway.FadeIn) == true;
    return isValid == true && ReadIdentity(row.Get("from"), outDoorway.From) == true &&
           ReadIdentity(row.Get("to"), outDoorway.Destination.World) == true &&
           ReadIdentity(row.Get("spawn"), outDoorway.Destination.Spawn) == true &&
           ReadRegion(row, outDoorway.CentreWorld, outDoorway.ReachMetres);
}
} // namespace

void DoorwayTransition::Begin(const WorldDoorway& doorway) noexcept
{
    mDoorwayOrNull = &doorway;
    mSample = 0;
    mPhase = doorway.FadeOut.IsEmpty() == true ? Phase::Load : Phase::Cover;
}

bool DoorwayTransition::IsActive() const noexcept
{
    return mPhase != Phase::Idle;
}

const WorldDestination* DoorwayTransition::TakeDestinationOrNull() noexcept
{
    if (mPhase != Phase::Load)
    {
        return nullptr;
    }
    // Admission polls synchronously. Leave the last accepted black frame up during those polls.
    mPhase = mDoorwayOrNull->FadeOut.IsEmpty() == true ? Phase::Idle : Phase::Covered;
    return &mDoorwayOrNull->Destination;
}

float32 DoorwayTransition::GetOpacity() const noexcept
{
    switch (mPhase)
    {
        case Phase::Cover:
            return mDoorwayOrNull->FadeOut[mSample];
        case Phase::Reveal:
            return mDoorwayOrNull->FadeIn[mSample];
        case Phase::Load:
        case Phase::Covered:
            return 1;
        case Phase::Idle:
            return 0;
    }
    return 0;
}

void DoorwayTransition::OnPresented() noexcept
{
    if (mPhase == Phase::Cover && ++mSample == mDoorwayOrNull->FadeOut.GetSize())
    {
        mPhase = Phase::Load;
    }
    else if (mPhase == Phase::Covered)
    {
        // Both the first destination frame and a rejected load's retained frame must present black.
        mPhase = Phase::Reveal;
        mSample = 0;
    }
    else if (mPhase == Phase::Reveal && ++mSample == mDoorwayOrNull->FadeIn.GetSize())
    {
        mPhase = Phase::Idle;
        mDoorwayOrNull = nullptr;
    }
}

bool PlayerRoute::Load(std::string_view path) noexcept
{
    Array<uint8> bytes;
    if (ReadPlayerFile(path, MAX_ROUTE_BYTES, bytes) == false)
    {
        return false;
    }
    PlayerRoute candidate;
    parsing::ParseError error;
    parsing::JsonLimits limits;
    limits.MaxArrayElements = MAX_ROUTE_ENTRIES;
    if (candidate.mDocument.Read({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}, error, limits) !=
        parsing::ParseStatus::Ok)
    {
        return false;
    }
    const JsonValue root = candidate.mDocument.Root();
    const JsonValue start = root.Get("start");
    const JsonValue worlds = root.Get("worlds");
    const JsonValue doorways = root.Get("doorways");
    uint64 version = 0;
    const usize separator = path.rfind('/');
    const std::string_view directory = separator == std::string_view::npos ? "" : path.substr(0, separator + 1);
    const JsonValue pickups = root.Get("pickups");
    const bool hasRouteFields = pickups.Valid() == true
                                    ? root.Fields({"version", "start", "worlds", "doorways", "pickups"})
                                    : root.Fields({"version", "start", "worlds", "doorways"});
    if (hasRouteFields == false || root.Get("version").Integer(version) == false || version != ROUTE_VERSION ||
        start.Fields({"world", "spawn"}) == false ||
        ReadIdentity(start.Get("world"), candidate.mStart.World) == false ||
        ReadIdentity(start.Get("spawn"), candidate.mStart.Spawn) == false || worlds.Array() == false ||
        doorways.Array() == false || candidate.mDirectoryPrefix.TryAssign(directory) != StringStatus::Ok)
    {
        return false;
    }
    for (usize i = 0; i < worlds.Count(); ++i)
    {
        const JsonValue row = worlds.At(i);
        WorldFile world;
        if (row.Fields({"id", "snapshot"}) == false || ReadIdentity(row.Get("id"), world.Identity) == false ||
            row.Get("snapshot").String(world.File) == false || filesystem::ValidPath(world.File) == false ||
            world.File.find('/') != std::string_view::npos || world.File.ends_with(".luplay") == false ||
            candidate.hasWorld(world.Identity) == true || candidate.mWorlds.TryAdd(world) == false)
        {
            return false;
        }
    }
    if (candidate.hasWorld(candidate.mStart.World) == false)
    {
        return false;
    }
    for (usize i = 0; i < doorways.Count(); ++i)
    {
        WorldDoorway doorway;
        if (ReadDoorway(doorways.At(i), doorway) == false || candidate.hasWorld(doorway.From) == false ||
            candidate.hasWorld(doorway.Destination.World) == false ||
            candidate.mDoorways.TryAdd(Move(doorway)) == false)
        {
            return false;
        }
    }
    if (pickups.Valid() == true && pickups.Array() == false)
    {
        LUDUS_LOG_ERROR(LOG_ROUTE, "{} / pickups must be an array. Supply one row per collectible prop.", path);
        return false;
    }
    for (usize i = 0; i < pickups.Count(); ++i)
    {
        const JsonValue row = pickups.At(i);
        WorldPickup pickup;
        std::string_view retention;
        if (row.Fields({"world", "entity", "position", "reach", "retention"}) == false ||
            ReadIdentity(row.Get("world"), pickup.World) == false || candidate.hasWorld(pickup.World) == false ||
            ReadIdentity(row.Get("entity"), pickup.Entity) == false ||
            row.Get("retention").String(retention) == false || (retention != "session" && retention != "visit"))
        {
            LUDUS_LOG_ERROR(LOG_ROUTE,
                            "{} / pickups[{}]: provide a route world, prop entity, position, reach and "
                            "retention of session or visit.",
                            path,
                            i);
            return false;
        }
        if (ReadRegion(row, pickup.CentreWorld, pickup.ReachMetres) == false)
        {
            LUDUS_LOG_ERROR(LOG_ROUTE,
                            "{} / pickups[{}] / {} / {}: set position to three finite World coordinates "
                            "and reach to {} through {} metres.",
                            path,
                            i,
                            pickup.World,
                            pickup.Entity,
                            format::MIN_PLAYABLE_INTERACT_REACH_METRES,
                            format::MAX_PLAYABLE_INTERACT_REACH_METRES);
            return false;
        }
        for (const WorldPickup& existing : candidate.mPickups)
        {
            if (existing.World == pickup.World && existing.Entity == pickup.Entity)
            {
                LUDUS_LOG_ERROR(LOG_ROUTE,
                                "{} / pickups[{}]: remove the duplicate binding for {} / {}.",
                                path,
                                i,
                                pickup.World,
                                pickup.Entity);
                return false;
            }
        }
        pickup.ShouldRetain = retention == "session";
        if (candidate.mPickups.TryAdd(pickup) == false)
        {
            return false;
        }
    }
    *this = Move(candidate);
    return true;
}

bool PlayerRoute::hasWorld(std::string_view world) const noexcept
{
    for (const WorldFile& file : mWorlds)
    {
        if (file.Identity == world)
        {
            return true;
        }
    }
    return false;
}

BorrowedView<WorldPickup> PlayerRoute::GetPickups() noexcept
{
    return mPickups.AsView();
}

WorldDestination PlayerRoute::GetStart() const noexcept
{
    return mStart;
}

bool PlayerRoute::FindSnapshot(std::string_view world, String& outPath) const noexcept
{
    for (const WorldFile& file : mWorlds)
    {
        if (file.Identity == world)
        {
            String path;
            if (path.TryAssign(mDirectoryPrefix.GetView()) != StringStatus::Ok ||
                path.TryAppend(file.File) != StringStatus::Ok)
            {
                return false;
            }
            outPath = Move(path);
            return true;
        }
    }
    return false;
}

const WorldDoorway* PlayerRoute::FindDoorway(std::string_view from, math::Vector3d eyeWorld) const noexcept
{
    const WorldDoorway* doorwayOrNull = nullptr;
    float64 nearestSquared = 0;
    for (const WorldDoorway& doorway : mDoorways)
    {
        const float64 distanceSquared = math::LengthSquared(doorway.CentreWorld - eyeWorld);
        if (doorway.From == from && distanceSquared <= doorway.ReachMetres * doorway.ReachMetres &&
            (doorwayOrNull == nullptr || distanceSquared < nearestSquared))
        {
            nearestSquared = distanceSquared;
            doorwayOrNull = &doorway;
        }
    }
    return doorwayOrNull;
}
} // namespace ludus::first_person
