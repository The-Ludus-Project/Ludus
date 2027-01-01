#pragma once

#include "player_voxels.h"
#include "walk_trial.h"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

namespace ludus::first_person
{
/// Applies the voxel changes of a walk plan to the presented World and keeps what each one did.
class PlayerVoxelRecord final
{
public:
    /// Apply one planned change. A rejected change is recorded, not an error of the plan.
    /// @return False when the record runs out of memory.
    [[nodiscard]] bool Apply(const WalkVoxelAction& action,
                             foundation::uint64 tick,
                             PlayerVoxels& inoutVoxels,
                             gameplay::traversal::WalkingController& inoutWalk,
                             cooked_scene::CookedSceneInputs& inoutScene) noexcept;
    /// Keep how long the renderer took to accept the scene that has every edit so far.
    /// @param seconds Added to each successful edit that no earlier call covered.
    void RecordUpdate(foundation::float64 seconds) noexcept;
    /// Whether the plan has asked for no voxel change yet.
    [[nodiscard]] bool IsEmpty() const noexcept;
    /// Write the changes, their timings and the final box poses as one JSON object.
    /// @param outBytes Replaced on success.
    [[nodiscard]] bool TryWrite(const PlayerVoxels& voxels,
                                foundation::Array<foundation::uint8>& outBytes) const noexcept;

private:
    struct Drop final
    {
        foundation::uint64 Tick = 0;
        gameplay::voxel::VoxelSimulationStatus Status = gameplay::voxel::VoxelSimulationStatus::Success;
    };
    foundation::Array<PlayerVoxelEdit> mEdits;
    foundation::Array<Drop> mDrops;
    foundation::usize mDrawnEdits = 0; ///< Edits that RecordUpdate has covered.
};
} // namespace ludus::first_person
