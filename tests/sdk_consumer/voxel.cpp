// Installed-SDK evidence for voxel content: the installed Ludus::ContentVoxel and Ludus::VoxelFormat must parse,
// import, cook and cast the golden corpus to the native digest. See docs/modules/content/voxel.md.
#include "voxel_golden_corpus.h"

bool ExerciseInstalledVoxel() noexcept
{
    return ludus::content::voxel::testing::RunVoxelGoldenCorpus() == true;
}
