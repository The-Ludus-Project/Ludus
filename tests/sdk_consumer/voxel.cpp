// Installed-SDK evidence for voxel content: the installed Ludus::ContentVoxel and Ludus::VoxelFormat must parse,
// import, cook and cast the golden corpus to the native digest. See docs/modules/content/voxel.md.
#include "voxel_golden_corpus.h"

#include <ludus/foundation/base/types.h>

bool ExerciseVoxelPlay(ludus::foundation::uint64& outRebuildNanoseconds,
                       ludus::foundation::uint64& outEditNanoseconds) noexcept;

bool ExerciseInstalledVoxel() noexcept
{
    ludus::foundation::uint64 rebuildNanoseconds = 0;
    ludus::foundation::uint64 editNanoseconds = 0;
    return ludus::content::voxel::testing::RunVoxelGoldenCorpus() == true &&
           ExerciseVoxelPlay(rebuildNanoseconds, editNanoseconds) == true && editNanoseconds >= rebuildNanoseconds;
}
