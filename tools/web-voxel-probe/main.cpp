// Browser determinism evidence for Ludus::ContentVoxel: the golden corpus must reproduce the digest recorded from
// the native build. See docs/modules/content/voxel.md#determinism-evidence.
#include <voxel_golden_corpus.h>

int main()
{
    return ludus::content::voxel::testing::RunVoxelGoldenCorpus() == true ? 0 : 1;
}
