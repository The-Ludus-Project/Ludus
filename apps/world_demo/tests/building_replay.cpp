#include "building/building_world.h"
#include "building/courtyard.h"

#include <ludus/content/content.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace
{
using namespace ludus::world_demo::building;
using ludus::foundation::StaticArray;
namespace content = ludus::content;
constexpr std::string_view FILE_NAME = "courtyard.building";
constexpr int ARGUMENT_COUNT = 3;
constexpr usize LOOP_LENGTH = 20;
constexpr StaticArray<PlanPoint, LOOP_LENGTH> LOOP{{
    {7, 1}, {7, 2}, {6, 2},  {5, 2},  {5, 3},  {5, 4},  {5, 5},  {5, 6}, {6, 6}, CONTROL,
    {8, 6}, {9, 6}, {10, 6}, {10, 5}, {10, 4}, {10, 3}, {10, 2}, {9, 2}, {8, 2}, {7, 2},
}};

bool Cook(std::string_view directory) noexcept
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
    content::Bytes existing;
    const content::Status status = content::ReadFile(directory, FILE_NAME, MAX_PRODUCT_BYTES, existing);
    const GenerationDigest expected = content::Hash(existing.Data());
    const ludus::foundation::BorrowedView<const uint8> bytes = session.GetProduct();
    return content::SaveFile(directory,
                             FILE_NAME,
                             {bytes.GetDataOrNull(), bytes.GetSize()},
                             status == content::Status::Ok ? &expected : nullptr) == content::Status::Ok;
}

bool Replay(std::string_view directory) noexcept
{
    content::Bytes product;
    BuildingWorld world;
    if (content::ReadFile(directory, FILE_NAME, MAX_PRODUCT_BYTES, product) != content::Status::Ok ||
        world.TryLoad({product.Data().data(), product.Data().size()}) == false || world.Player != START ||
        world.IsOpen == true || world.Action.Id != SWITCH || world.Action.Revision != 3)
    {
        return false;
    }
    usize selected = 0;
    for (const Placement& placement : world.Placements.GetValues())
    {
        const FacadeSlot& slot = placement.Shape;
        if (slot.Identity.Scope != BUILDING)
        {
            return false;
        }
        if (slot.Identity.Span == FRONT)
        {
            if (slot.Start.X < 9 && slot.Start.X + slot.Width > 7)
            {
                return false;
            }
            if (slot.Sill == SILL)
            {
                if (slot.Floor != 1 || (slot.Start.X != 3 && slot.Start.X != 9))
                {
                    return false;
                }
                ++selected;
            }
        }
    }
    if (selected != 2)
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
    const bool isOk = mode == "cook" ? Cook(arguments[2]) : (mode == "play" && Replay(arguments[2]) == true);
    return isOk == true ? 0 : 1;
}
