#include "building/building_world.h"

#include <ludus/gameplay/world/entity_id.h>
#include <ludus/gameplay/world/status.h>

namespace ludus::world_demo::building
{
namespace
{
constexpr uint32 PRODUCT_VERSION = 1;
constexpr usize PLACEMENT_BYTES = sizeof(uint32) + 11 * sizeof(uint16);
constexpr usize HEADER_BYTES = 2 * sizeof(uint32) + sizeof(uint16) * 6 + sizeof(uint32) + sizeof(uint8);
static_assert(HEADER_BYTES + MAX_INSTANCES * PLACEMENT_BYTES + GENERATION_DIGEST_BYTES <= MAX_PRODUCT_BYTES);

void WritePoint(PlanPoint point, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt16(point.X);
    inoutWriter.WriteUInt16(point.Z);
}

PlanPoint ReadPoint(GenerationByteReader& inoutReader) noexcept
{
    return {inoutReader.ReadUInt16(), inoutReader.ReadUInt16()};
}

void WritePlacement(const Placement& placement, GenerationByteWriter& inoutWriter) noexcept
{
    const FacadeSlot& shape = placement.Shape;
    inoutWriter.WriteUInt32(shape.Identity.Scope);
    inoutWriter.WriteUInt16(shape.Identity.Span);
    inoutWriter.WriteUInt16(shape.Identity.Slot);
    WritePoint(shape.Start, inoutWriter);
    inoutWriter.WriteUInt16(shape.Width);
    inoutWriter.WriteUInt16(shape.Floor);
    inoutWriter.WriteUInt16(shape.Module);
    inoutWriter.WriteUInt16(shape.Sill);
    inoutWriter.WriteUInt16(placement.Room);
    inoutWriter.WriteUInt16(placement.East);
    inoutWriter.WriteUInt16(placement.South);
}

Placement ReadPlacement(GenerationByteReader& inoutReader) noexcept
{
    const AssemblyIdentity id{inoutReader.ReadUInt32(), inoutReader.ReadUInt16(), inoutReader.ReadUInt16()};
    const FacadeSlot shape{id,
                           ReadPoint(inoutReader),
                           inoutReader.ReadUInt16(),
                           inoutReader.ReadUInt16(),
                           inoutReader.ReadUInt16(),
                           inoutReader.ReadUInt16()};
    return {shape, inoutReader.ReadUInt16(), inoutReader.ReadUInt16(), inoutReader.ReadUInt16()};
}

bool IsFloor(const PlanCell& cell) noexcept
{
    return cell.Room != 0 && cell.IsBlocked == false;
}

void Cook(const BuildingInput& input, const BuildingPlan& plan, usize count, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt32(PRODUCT_VERSION);
    outWriter.WriteUInt32(static_cast<uint32>(count));
    WritePoint(input.Start, outWriter);
    outWriter.WriteUInt16(input.Action.Id);
    outWriter.WriteUInt16(input.Action.Door);
    WritePoint(input.Action.At, outWriter);
    outWriter.WriteUInt32(input.Action.Revision);
    outWriter.WriteUInt8(input.Action.CanUnlock == true ? 1 : 0);
    for (usize i = 0; i < plan.Cells.GetSize(); ++i)
    {
        const PlanCell& cell = plan.Cells[i];
        if (IsFloor(cell) == true)
        {
            const PlanPoint point{static_cast<uint16>(i % plan.Width), static_cast<uint16>(i / plan.Width)};
            const uint16 slot = static_cast<uint16>(point.Z * MAX_BUILDING_AXIS + point.X);
            WritePlacement({{{input.Building, 0, slot}, point, 1, 0, cell.Module, 0}, cell.Room, cell.East, cell.South},
                           outWriter);
        }
    }
    for (const FacadeSlot& shape : plan.Slots)
    {
        WritePlacement({shape}, outWriter);
    }
    outWriter.WriteDigest(outWriter.ComputeDigest());
}
} // namespace

const Placement* BuildingWorld::FindFloor(PlanPoint point) const noexcept
{
    for (const Placement& placement : Placements.GetValues())
    {
        if (placement.Room != 0 && placement.Shape.Start == point)
        {
            return &placement;
        }
    }
    return nullptr;
}

bool BuildingWorld::TryMove(PlanPoint destination) noexcept
{
    const Placement* fromOrNull = FindFloor(Player);
    const Placement* toOrNull = FindFloor(destination);
    if (fromOrNull == nullptr || toOrNull == nullptr)
    {
        return false;
    }
    uint16 opening = 0;
    if (Player.X == destination.X && (Player.Z + 1 == destination.Z || destination.Z + 1 == Player.Z))
    {
        opening = Player.Z < destination.Z ? fromOrNull->South : toOrNull->South;
    }
    else if (Player.Z == destination.Z && (Player.X + 1 == destination.X || destination.X + 1 == Player.X))
    {
        opening = Player.X < destination.X ? fromOrNull->East : toOrNull->East;
    }
    else
    {
        return false;
    }
    if (fromOrNull->Room != toOrNull->Room &&
        (opening == 0 || (opening == Action.Door && Action.Id != 0 && IsOpen == false)))
    {
        return false;
    }
    Player = destination;
    return true;
}

void BuildingWorld::Interact(bool isPressed) noexcept
{
    if (isPressed == true && WasPressed == false && Action.Id != 0 && Player == Action.At && Action.CanUnlock == true)
    {
        IsOpen = true;
    }
    WasPressed = isPressed;
}

bool BuildingWorld::TryLoad(foundation::BorrowedView<const uint8> bytes) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() < HEADER_BYTES + GENERATION_DIGEST_BYTES ||
        bytes.GetSize() > MAX_PRODUCT_BYTES)
    {
        return false;
    }
    GenerationByteReader reader(bytes);
    if (reader.ReadUInt32() != PRODUCT_VERSION)
    {
        return false;
    }
    const uint32 count = reader.ReadUInt32();
    if (count == 0 || count > MAX_INSTANCES ||
        bytes.GetSize() != HEADER_BYTES + count * PLACEMENT_BYTES + GENERATION_DIGEST_BYTES)
    {
        return false;
    }
    BuildingWorld next;
    next.Player = ReadPoint(reader);
    next.Action = {reader.ReadUInt16(),
                   reader.ReadUInt16(),
                   ReadPoint(reader),
                   reader.ReadUInt32(),
                   reader.ReadUInt8() == 1};
    if (next.Registry.TryInitialize(count) != world::Status::Success ||
        next.Placements.TryInitialize(next.Registry) != world::Status::Success)
    {
        return false;
    }
    for (uint32 i = 0; i < count; ++i)
    {
        const Placement placement = ReadPlacement(reader);
        world::EntityId entity;
        if (placement.Shape.Module == 0 || placement.Shape.Width == 0 ||
            placement.Shape.Start.X + placement.Shape.Width > MAX_BUILDING_AXIS ||
            placement.Shape.Start.Z >= MAX_BUILDING_AXIS ||
            (placement.Room == 0) != (placement.Shape.Identity.Span != 0) ||
            next.Registry.TryCreate(entity) != world::Status::Success ||
            next.Placements.TryInsert(next.Registry, entity, placement) != world::Status::Success)
        {
            return false;
        }
    }
    if (reader.ReadDigest() !=
            ComputeGenerationDigest({bytes.GetDataOrNull(), bytes.GetSize() - GENERATION_DIGEST_BYTES}) ||
        reader.IsAtEnd() == false || next.FindFloor(next.Player) == nullptr)
    {
        return false;
    }
    *this = foundation::Move(next);
    return true;
}

GenerationStatus BuildingSession::Stage(const BuildingInput& input, Budget budget) noexcept
{
    Discard();
    if (TryPlanBuilding(input, mCache, mPreview) != GenerationStatus::Success)
    {
        return mPreview.Status;
    }
    usize count = mPreview.Slots.GetSize();
    for (const PlanCell& cell : mPreview.Cells)
    {
        if (IsFloor(cell) == true)
        {
            ++count;
        }
    }
    const usize bytes = HEADER_BYTES + count * PLACEMENT_BYTES + GENERATION_DIGEST_BYTES;
    if (count + mActive.Placements.GetValues().GetSize() > budget.PeakPlacements ||
        bytes + GetProduct().GetSize() > budget.PeakCookedBytes)
    {
        mPreview.Status = GenerationStatus::CapacityExceeded;
        return mPreview.Status;
    }
    Cook(input, mPreview, count, mCandidate);
    if (mCandidate.HasFailed() == true)
    {
        mPreview.Status = GenerationStatus::OutOfMemory;
    }
    return mPreview.Status;
}

GenerationStatus BuildingSession::Publish(uint64 revision) noexcept
{
    if (revision != mRevision)
    {
        return GenerationStatus::StaleCandidate;
    }
    if (mPreview.Status != GenerationStatus::Success || mCandidate.GetBytes().IsEmpty() == true)
    {
        return GenerationStatus::NotReady;
    }
    if (mActive.TryLoad(mCandidate.GetBytes()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    mAccepted = foundation::Move(mCandidate);
    return GenerationStatus::Success;
}

void BuildingSession::Discard() noexcept
{
    ++mRevision;
    mCandidate = {};
    mPreview = {};
}
} // namespace ludus::world_demo::building
