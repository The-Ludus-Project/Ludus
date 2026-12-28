#include "building/building_world.h"
#include "building/courtyard.h"
#include "courtyard_oracle.h"

#include <ludus/content/content.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace
{
using namespace ludus::world_demo::building;
using ludus::foundation::StaticArray;
namespace content = ludus::content;
enum class Variant : uint8
{
    Restored,
    AlternateSeed,
    SharedWindows,
    WiderBay,
    Neighbor,
};

struct Product final
{
    Variant Edit;
    std::string_view File;
};

constexpr usize PRODUCT_COUNT = 5;
constexpr StaticArray<Product, PRODUCT_COUNT> PRODUCTS{{
    {Variant::Restored, "courtyard.building"},
    {Variant::AlternateSeed, "courtyard-seed.building"},
    {Variant::SharedWindows, "courtyard-shared.building"},
    {Variant::WiderBay, "courtyard-wide.building"},
    {Variant::Neighbor, "courtyard-lot.building"},
}};
constexpr int ARGUMENT_COUNT = 3;
constexpr usize LOOP_LENGTH = 20;
constexpr StaticArray<PlanPoint, LOOP_LENGTH> LOOP{{
    {7, 1}, {7, 2}, {6, 2},  {5, 2},  {5, 3},  {5, 4},  {5, 5},  {5, 6}, {6, 6}, CONTROL,
    {8, 6}, {9, 6}, {10, 6}, {10, 5}, {10, 4}, {10, 3}, {10, 2}, {9, 2}, {8, 2}, {7, 2},
}};

bool Cook(std::string_view directory, Product product) noexcept
{
    Courtyard draft;
    BuildingSession session;
    if (draft.Prepare() == false || session.Stage(draft.Input) != GenerationStatus::Success ||
        session.Publish(session.GetRevision()) != GenerationStatus::Success)
    {
        return false;
    }
    draft.Input.Action.CanUnlock = false;
    ++draft.Input.Action.Revision;
    if (session.Stage(draft.Input) != GenerationStatus::ConstraintFailed ||
        session.GetPreview().Failure != PlanFailure::Action || session.GetActive().FindFloor(START) == nullptr)
    {
        return false;
    }
    draft.Input.Action.CanUnlock = true;
    ++draft.Input.Action.Revision;
    if (session.Stage(draft.Input) != GenerationStatus::Success ||
        session.Publish(session.GetRevision()) != GenerationStatus::Success)
    {
        return false;
    }
    // Start each isolated edit with the same accepted shell and warmed facade cache.
    switch (product.Edit)
    {
        case Variant::AlternateSeed:
            draft.Input.Seed = ALTERNATE_SEED;
            break;
        case Variant::SharedWindows:
            draft.Input.Facade.SharedWindow = EDITED_WINDOW;
            break;
        case Variant::WiderBay:
            draft.Input.Facade.RightWidth = 4;
            break;
        case Variant::Neighbor:
            draft.Input.Context = {&NEIGHBOR, 1};
            break;
        case Variant::Restored:
            break;
    }
    if (product.Edit != Variant::Restored)
    {
        if (session.Stage(draft.Input) != GenerationStatus::Success ||
            session.Publish(session.GetRevision()) != GenerationStatus::Success)
        {
            return false;
        }
    }
    content::Bytes existing;
    const content::Status status = content::ReadFile(directory, product.File, MAX_PRODUCT_BYTES, existing);
    const GenerationDigest expected = content::Hash(existing.Data());
    const ludus::foundation::BorrowedView<const uint8> bytes = session.GetProduct();
    return content::SaveFile(directory,
                             product.File,
                             {bytes.GetDataOrNull(), bytes.GetSize()},
                             status == content::Status::Ok ? &expected : nullptr) == content::Status::Ok;
}

// Independent row-major oracle for the serialized shell, including every positive-axis opening.
bool MatchesShell(const BuildingWorld& world, Variant edit) noexcept
{
    using ludus::world_demo::building::oracle::MASK;
    constexpr usize ROOM_LABELS = EXIT_ROOM + 1;
    constexpr StaticArray<uint16, ROOM_LABELS> ORIGINAL{{0, STONE, TIMBER, STONE, STONE, TIMBER, STONE}};
    constexpr StaticArray<uint16, ROOM_LABELS> ALTERNATE{{0, STONE, STONE, STONE, TIMBER, STONE, STONE}};
    const StaticArray<uint16, ROOM_LABELS>& modules = edit == Variant::AlternateSeed ? ALTERNATE : ORIGINAL;
    struct Opening final
    {
        PlanPoint At;
        uint16 East;
        uint16 South;
    };
    constexpr StaticArray<Opening, DOOR_COUNT> OPENINGS{{
        {{7, 0}, 0, 11},
        {{5, 2}, 0, 12},
        {{10, 2}, 0, 13},
        {{5, 5}, 0, 14},
        {{10, 5}, 0, 15},
        {{13, 6}, 16, 0},
    }};
    usize floors = 0;
    for (uint16 z = 0; z < ROWS; ++z)
    {
        for (uint16 x = 0; x < COLUMNS; ++x)
        {
            const PlanPoint point{x, z};
            const Placement* floorOrNull = world.FindFloor(point);
            const uint16 room = static_cast<uint16>(MASK[z][x] - '0');
            if (room == 0)
            {
                if (floorOrNull != nullptr)
                {
                    return false;
                }
                continue;
            }
            Opening opening{};
            for (const Opening& candidate : OPENINGS)
            {
                if (candidate.At == point)
                {
                    opening = candidate;
                    break;
                }
            }
            const AssemblyIdentity id{BUILDING, 0, static_cast<uint16>(z * MAX_BUILDING_AXIS + x)};
            const Placement expected{{id, point, 1, 0, modules[room], 0}, room, opening.East, opening.South};
            if (floorOrNull == nullptr || *floorOrNull != expected)
            {
                return false;
            }
            ++floors;
        }
    }
    constexpr usize SLOT_COUNT = 8;
    constexpr StaticArray<uint16, SLOT_COUNT> IDS{{0, 1, 32, 33, 64, 65, 96, 97}};
    constexpr usize BAYS = 4;
    constexpr StaticArray<uint16, BAYS> STARTS{{0, 3, 9, 12}};
    usize matched = floors;
    for (usize i = 0; i < SLOT_COUNT; ++i)
    {
        const uint16 slot = IDS[i];
        const bool isWide = edit == Variant::WiderBay;
        if (isWide == true && (slot == 33 || slot == 97))
        {
            continue;
        }
        const uint16 x = STARTS[i % BAYS];
        const uint16 floor = static_cast<uint16>(i / BAYS);
        const uint16 width = isWide == true && x == 9 ? 7 : (i % 2 == 0 ? 3 : 4);
        const bool isCovered = edit == Variant::Neighbor && x < 7;
        const uint16 module = isCovered == true
                                  ? (x == 0 ? WALL : SCREEN)
                                  : (edit == Variant::SharedWindows && floor == 0 ? EDITED_WINDOW : WINDOW);
        const uint16 sill = (slot == 65 || slot == 96) && isCovered == false ? SILL : 0;
        const Placement expected{{{BUILDING, FRONT, slot}, {x, 1}, width, floor, module, sill}};
        for (const Placement& placement : world.Placements.GetValues())
        {
            if (placement == expected)
            {
                ++matched;
                break;
            }
        }
    }
    const usize expectedCount = floors + SLOT_COUNT - (edit == Variant::WiderBay ? 2 : 0);
    return matched == expectedCount && world.Placements.GetValues().GetSize() == expectedCount;
}

bool Replay(std::string_view directory, Product product) noexcept
{
    content::Bytes bytes;
    BuildingWorld world;
    if (content::ReadFile(directory, product.File, MAX_PRODUCT_BYTES, bytes) != content::Status::Ok ||
        world.TryLoad({bytes.Data().data(), bytes.Data().size()}) == false || world.Player != START ||
        world.IsOpen == true || world.Action.Id != SWITCH || world.Action.Revision != 3)
    {
        return false;
    }
    if (MatchesShell(world, product.Edit) == false)
    {
        return false;
    }
    for (const PlanPoint point : LOOP)
    {
        if (world.TryMove(point) == false)
        {
            return false;
        }
    }
    // Return through the east corridor. A held key is not a fresh interaction.
    world.Interact(true);
    for (usize i = LOOP_LENGTH - 1; i > 9; --i)
    {
        if (world.TryMove(LOOP[i - 1]) == false)
        {
            return false;
        }
    }
    world.Interact(true);
    for (uint16 x = CONTROL.X + 1; x <= BEFORE_GATE.X; ++x)
    {
        if (world.TryMove({x, CONTROL.Z}) == false)
        {
            return false;
        }
    }
    if (world.TryMove(AFTER_GATE) == true || world.Player != BEFORE_GATE)
    {
        return false;
    }
    for (uint16 x = BEFORE_GATE.X; x > CONTROL.X; --x)
    {
        if (world.TryMove({static_cast<uint16>(x - 1), CONTROL.Z}) == false)
        {
            return false;
        }
    }
    world.Interact(false);
    world.Interact(true);
    for (uint16 x = CONTROL.X + 1; x <= GOAL.X; ++x)
    {
        if (world.TryMove({x, CONTROL.Z}) == false)
        {
            return false;
        }
    }
    return world.Player == GOAL;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != ARGUMENT_COUNT)
    {
        return 1;
    }
    const std::string_view mode(arguments[1]);
    for (const Product product : PRODUCTS)
    {
        const bool isOk =
            mode == "cook" ? Cook(arguments[2], product) : (mode == "play" && Replay(arguments[2], product) == true);
        if (isOk == false)
        {
            return 1;
        }
    }
    return 0;
}
