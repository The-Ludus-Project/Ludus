#include "game_checkpoint_fixture.h"

#include <ludus/runtime/game_api/checkpoint.h>

#include <cstdio>

int main()
{
    using ludus::runtime::game_api::ComputeCheckpointDigest;
    using ludus::tests::GAME_CHECKPOINT_BODY;
    using ludus::tests::GAME_CHECKPOINT_DIGEST;

    constexpr ludus::foundation::uint64 EMPTY_DIGEST = 0xCBF29CE484222325ULL;
    static_assert(ComputeCheckpointDigest({}) == EMPTY_DIGEST);

    if (ComputeCheckpointDigest({GAME_CHECKPOINT_BODY, sizeof(GAME_CHECKPOINT_BODY)}) != GAME_CHECKPOINT_DIGEST)
    {
        std::fputs("Installed GameApi changed the pre-refactor fixture checkpoint digest.\n", stderr);
        return 1;
    }
    return 0;
}
