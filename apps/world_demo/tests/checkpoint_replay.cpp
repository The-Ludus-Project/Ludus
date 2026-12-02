// Fixed byte controls for the production world model in source and installed-SDK builds.
#include "internal/world.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <fstream>
#include <iostream>
#include <string>

namespace
{
using namespace ludus::world_demo;
using ludus::foundation::math::RandomCheckpointStatus;
constexpr usize ONE_SHRUB_CHECKPOINT_BYTES = 102;
using Checkpoint = StaticArray<uint8, ONE_SHRUB_CHECKPOINT_BYTES>;

// Frozen LWDS/LRCP record captured by the released v1 writer. These offsets and expectations
// deliberately do not depend on the writer, generated layout or current native defaults.
constexpr uint64 SAVED_SEED = 0x4c75647573000002ULL;
constexpr uint64 SHRUB_SCOPE = 0x00010101fffbfffdULL;
constexpr usize ORDINAL_OFFSET = 84;
constexpr usize VARIANT_OFFSET = 100;
constexpr usize STATE_OFFSET = 101;

bool ReadFixture(const std::string& path, Checkpoint& outBytes)
{
    std::ifstream input(path, std::ios::binary);
    return input.read(reinterpret_cast<char*>(outBytes.data()), outBytes.size()).good() == true &&
           input.peek() == std::ifstream::traits_type::eof();
}

bool HasState(const Session& session, bool isHarvested, uint8 ticks, uint8 variant, uint32 ordinal)
{
    if (session.Seed.Value != SAVED_SEED || session.GetTombstones().size() != 1)
    {
        return false;
    }
    const Tombstone& shrub = session.GetTombstones()[0];
    return shrub.Scope == SHRUB_SCOPE && shrub.Variant == variant && shrub.RegrowOrdinal == ordinal &&
           shrub.IsHarvested == isHarvested && shrub.RemainingRegrowTicks == ticks;
}

bool LoadShrubs(Session& inoutSession)
{
    std::string room(BuiltinLevel("first-room"));
    const usize layer = room.find("\"cell_size\": 250");
    if (layer == std::string::npos)
    {
        return false;
    }
    room.insert(layer, "\"harvestable\": true, ");
    if (inoutSession.RequestLoad(room).Error != LevelError::None)
    {
        return false;
    }
    while (inoutSession.GetLoadStage() != LoadStage::Ready)
    {
        if (inoutSession.PollLoad() != Status::Success)
        {
            return false;
        }
    }
    return inoutSession.Activate();
}

bool CheckRegrowth(Session& inoutSession, uint8 ticks)
{
    if (LoadShrubs(inoutSession) == false)
    {
        return false;
    }
    GameWorld& world = inoutSession.World();
    const std::span<const Placement> placements = world.GetPlacements();
    usize index = 0;
    while (index < placements.size() && placements[index].Scope != SHRUB_SCOPE)
    {
        ++index;
    }
    if (index == placements.size())
    {
        return false;
    }
    const PlacementState& shrub = world.GetPlacementStates()[index];
    if (shrub.IsHarvested == false || shrub.RegrowAtTick != ticks || shrub.RegrowOrdinal != 1)
    {
        return false;
    }
    for (uint32 tick = 1; tick < ticks; ++tick)
    {
        if (world.RunTick({}) != Status::Success || shrub.IsHarvested == false || shrub.RegrowOrdinal != 1)
        {
            return false;
        }
    }
    return world.RunTick({}) == Status::Success && shrub.IsHarvested == false && shrub.RegrowOrdinal == 2;
}

struct FixtureExpectation final
{
    const Checkpoint& Canonical;
    uint8 RemainingTicks;
};

bool CheckFixture(const Checkpoint& source, const FixtureExpectation& expected)
{
    Session session;
    if (session.TryRestoreCheckpoint(source) != RandomCheckpointStatus::Success ||
        HasState(session, true, expected.RemainingTicks, 0, 1) == false)
    {
        return false;
    }
    Checkpoint encoded{};
    usize written = 0;
    if (session.TrySaveCheckpoint(encoded, written) != RandomCheckpointStatus::Success ||
        written != expected.Canonical.size() || encoded != expected.Canonical)
    {
        return false;
    }
    Session reread;
    return reread.TryRestoreCheckpoint(encoded) == RandomCheckpointStatus::Success &&
           CheckRegrowth(reread, expected.RemainingTicks) == true &&
           CheckRegrowth(session, expected.RemainingTicks) == true;
}

// Thanks to Claessen and Hughes, “QuickCheck”, ICFP 2000, and Baudry et al., “Generative AI to
// Generate Test Data Generators”, IEEE Software 41(6): generate legal old records from their own
// layout and report a reproducible seed. Both old flag values and both shrub variants are covered.
bool CheckGenerated(const Checkpoint& frozen, uint32 seed)
{
    const uint8 harvested = static_cast<uint8>(seed & 1U);
    const uint8 variant = static_cast<uint8>((seed >> 1U) & 1U);
    const uint32 ordinal = seed == 0 ? 1 : seed == 1 ? 0xffffffffU : seed * 2654435761U;
    Checkpoint old = frozen;
    for (usize byte = 0; byte < sizeof(ordinal); ++byte)
    {
        old[ORDINAL_OFFSET + byte] = static_cast<uint8>(ordinal >> (byte * 8));
    }
    old[VARIANT_OFFSET] = variant;
    old[STATE_OFFSET] = harvested;
    Session session;
    if (session.TryRestoreCheckpoint(old) != RandomCheckpointStatus::Success ||
        HasState(session, harvested == 1, 0, variant, ordinal) == false)
    {
        return false;
    }
    Checkpoint current{};
    usize written = 0;
    if (session.TrySaveCheckpoint(current, written) != RandomCheckpointStatus::Success || written != current.size() ||
        current[STATE_OFFSET] != (harvested == 1 ? 0 : 255))
    {
        return false;
    }
    Session reread;
    return reread.TryRestoreCheckpoint(current) == RandomCheckpointStatus::Success &&
           HasState(reread, harvested == 1, 0, variant, ordinal) == true;
}

bool CheckRejection(Checkpoint broken, uint32 version, uint32 field)
{
    Session target;
    if (LoadShrubs(target) == false)
    {
        return false;
    }
    const uint64 hash = target.World().GetReplayHash();
    broken[STATE_OFFSET] = 127;
    const Checkpoint original = broken;
    SessionCheckpointDiagnostic diagnostic;
    return target.TryRestoreCheckpoint(broken, &diagnostic) == RandomCheckpointStatus::InvalidRecord &&
           diagnostic.SourceVersion == version && diagnostic.DestinationVersion == SESSION_CHECKPOINT_VERSION &&
           diagnostic.FieldId == field && target.World().GetReplayHash() == hash &&
           target.Seed.Value == DEFAULT_WORLD_SEED && target.GetTombstones().empty() == true && broken == original;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 2)
    {
        return 1;
    }
    const std::string directory = std::string(arguments[1]) + "/";
    Checkpoint old{};
    Checkpoint due{};
    Checkpoint fresh{};
    if (ReadFixture(directory + "harvested-v1.bin", old) == false ||
        ReadFixture(directory + "due-v2.bin", due) == false || ReadFixture(directory + "fresh-v2.bin", fresh) == false)
    {
        std::cerr << "Cannot read 102-byte LWDS fixtures from " << directory << '\n';
        return 1;
    }
    const FixtureExpectation dueState{ .Canonical = due, .RemainingTicks = 0 };
    const FixtureExpectation freshState{ .Canonical = fresh, .RemainingTicks = 60 };
    if (CheckFixture(old, dueState) == false || CheckFixture(due, dueState) == false ||
        CheckFixture(fresh, freshState) == false || CheckRejection(old, 1, 3) == false ||
        CheckRejection(due, 2, 4) == false)
    {
        std::cerr << "LWDS v1/v2 fixed checkpoint compatibility failed\n";
        return 1;
    }
    for (uint32 seed = 0; seed < 128; ++seed)
    {
        if (CheckGenerated(old, seed) == false)
        {
            std::cerr << "LWDS schema version 1, generator seed " << seed << '\n';
            return 1;
        }
    }
    return 0;
}
