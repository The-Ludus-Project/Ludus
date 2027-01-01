#include "player_voxel_record.h"

#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>

namespace ludus::first_person
{
using namespace foundation;
using gameplay::voxel::VoxelSimulationStatus;

namespace
{
std::string_view GetStatusName(VoxelSimulationStatus status) noexcept
{
    switch (status)
    {
        case VoxelSimulationStatus::Success:
            return "success";
        case VoxelSimulationStatus::InvalidArgument:
            return "invalid-argument";
        case VoxelSimulationStatus::InvalidGrid:
            return "invalid-grid";
        case VoxelSimulationStatus::UnsupportedPlacement:
            return "unsupported-placement";
        case VoxelSimulationStatus::InvalidPhase:
            return "invalid-phase";
        case VoxelSimulationStatus::InvalidEdit:
            return "invalid-edit";
        case VoxelSimulationStatus::Occupied:
            return "occupied";
        case VoxelSimulationStatus::CapacityExceeded:
            return "capacity-exceeded";
        case VoxelSimulationStatus::InvalidBody:
            return "invalid-body";
        case VoxelSimulationStatus::AllocationFailed:
            return "allocation-failed";
        case VoxelSimulationStatus::CollisionFailed:
            return "collision-failed";
        case VoxelSimulationStatus::Faulted:
            return "faulted";
    }
    return "faulted";
}

void WriteInteger(parsing::JsonWriter& inoutWriter, std::string_view prefix, uint64 value) noexcept
{
    inoutWriter.Raw(prefix);
    inoutWriter.Integer(value);
}

void WriteMilliseconds(parsing::JsonWriter& inoutWriter, std::string_view prefix, float64 seconds) noexcept
{
    constexpr float64 MILLISECONDS_PER_SECOND = 1000;
    inoutWriter.Raw(prefix);
    inoutWriter.Number(seconds * MILLISECONDS_PER_SECOND);
}

void WriteVector(parsing::JsonWriter& inoutWriter, std::string_view prefix, math::Vector3d value) noexcept
{
    inoutWriter.Raw(prefix);
    inoutWriter.Raw("[");
    inoutWriter.Number(value.X);
    inoutWriter.Raw(",");
    inoutWriter.Number(value.Y);
    inoutWriter.Raw(",");
    inoutWriter.Number(value.Z);
    inoutWriter.Raw("]");
}
} // namespace

bool PlayerVoxelRecord::Apply(const WalkVoxelAction& action,
                              uint64 tick,
                              PlayerVoxels& inoutVoxels,
                              gameplay::traversal::WalkingController& inoutWalk,
                              cooked_scene::CookedSceneInputs& inoutScene) noexcept
{
    switch (action.Kind)
    {
        case WalkVoxelAction::Kind::None:
            return true;
        case WalkVoxelAction::Kind::Edit:
            return mEdits.TryAdd(inoutVoxels.TryEdit(tick, action.Grid, action.Edit, inoutWalk, inoutScene));
        case WalkVoxelAction::Kind::DropBox:
            return mDrops.TryAdd(
            {
                .Tick = tick,
                .Status = inoutVoxels.TryDropBox(action.Grid,
                                                 action.CenterWorld,
                                                 action.HalfExtentsMetres,
                                                 action.VelocityWorld),
            });
    }
    return true;
}

void PlayerVoxelRecord::RecordUpdate(float64 seconds) noexcept
{
    for (; mDrawnEdits < mEdits.GetSize(); ++mDrawnEdits)
    {
        if (mEdits[mDrawnEdits].Edit.Status == VoxelSimulationStatus::Success)
        {
            mEdits[mDrawnEdits].RendererSeconds = seconds;
        }
    }
}

bool PlayerVoxelRecord::IsEmpty() const noexcept
{
    return mEdits.IsEmpty() == true && mDrops.IsEmpty() == true;
}

bool PlayerVoxelRecord::TryWrite(const PlayerVoxels& voxels, Array<uint8>& outBytes) const noexcept
{
    constexpr usize HEADER_BYTES = 256;
    constexpr usize ROW_BYTES = 512;
    const BorrowedView<const PlayerVoxels::Box> boxes = voxels.GetBoxes();
    Array<uint8> bytes;
    if (bytes.TryResize(HEADER_BYTES + (mEdits.GetSize() + mDrops.GetSize() + boxes.GetSize()) * ROW_BYTES) == false)
    {
        return false;
    }
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    WriteInteger(writer, R"({"version":1,"revision":)", voxels.GetRevision());
    writer.Raw(R"(,"edits":[)");
    for (usize index = 0; index < mEdits.GetSize(); ++index)
    {
        const PlayerVoxelEdit& edit = mEdits[index];
        WriteInteger(writer, index == 0 ? R"({"tick":)" : R"(,{"tick":)", edit.Tick);
        WriteInteger(writer, R"(,"grid":)", edit.Grid);
        writer.Raw(R"(,"status":)");
        writer.String(GetStatusName(edit.Edit.Status));
        WriteInteger(writer, R"(,"revision":)", edit.Edit.Revision);
        WriteInteger(writer, R"(,"changedCells":)", edit.Edit.ChangedCellCount);
        WriteInteger(writer, R"(,"rebuiltMeshes":)", edit.Edit.RebuiltMeshCount);
        WriteInteger(writer, R"(,"rebuiltColliders":)", edit.Edit.RebuiltColliderCount);
        WriteInteger(writer, R"(,"colliderTriangles":)", edit.Edit.RebuiltColliderTriangles);
        WriteMilliseconds(writer, R"(,"rebuildMilliseconds":)", edit.RebuildSeconds);
        WriteMilliseconds(writer, R"(,"editToCollisionMilliseconds":)", edit.ColliderSeconds);
        WriteMilliseconds(writer, R"(,"drawGeometryMilliseconds":)", edit.DrawSeconds);
        WriteMilliseconds(writer, R"(,"rendererMilliseconds":)", edit.RendererSeconds);
        writer.Raw("}");
    }
    writer.Raw(R"(],"drops":[)");
    for (usize index = 0; index < mDrops.GetSize(); ++index)
    {
        WriteInteger(writer, index == 0 ? R"({"tick":)" : R"(,{"tick":)", mDrops[index].Tick);
        writer.Raw(R"(,"status":)");
        writer.String(GetStatusName(mDrops[index].Status));
        writer.Raw("}");
    }
    writer.Raw(R"(],"boxes":[)");
    for (usize index = 0; index < boxes.GetSize(); ++index)
    {
        const PlayerVoxels::Box& box = boxes[index];
        WriteInteger(writer, index == 0 ? R"({"grid":)" : R"(,{"grid":)", box.Grid);
        writer.Raw(box.IsAlive == true ? R"(,"alive":true)" : R"(,"alive":false)");
        WriteVector(writer, R"(,"positionWorld":)", box.State.Pose.PositionWorld);
        WriteVector(writer, R"(,"velocityWorld":)", box.State.LinearVelocityWorld);
        writer.Raw("}");
    }
    writer.Raw("]}");
    std::span<const uint8> output;
    if (writer.Finish(output) != parsing::ParseStatus::Ok || bytes.TryResize(output.size()) == false)
    {
        return false;
    }
    outBytes = Move(bytes);
    return true;
}
} // namespace ludus::first_person
