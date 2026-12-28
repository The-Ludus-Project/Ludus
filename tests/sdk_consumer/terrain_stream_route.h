#pragma once

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/terrain/terrain_stream.h>

namespace ludus::gameplay::terrain::testing
{
struct Visit final
{
    foundation::uint64 IoNanoseconds = 0;
    foundation::uint64 InstallNanoseconds = 0;
    foundation::uint64 TotalNanoseconds = 0;
    TerrainStreamTrace Work;
};

struct ReturnTrace final
{
    foundation::uint64 EncodeNanoseconds = 0;
    foundation::uint64 RecookNanoseconds = 0;
    Visit Initial;
    Visit Replacement;
    Visit Outbound;
    Visit Destination;
    Visit Cold;
    Visit Warm;
};

/// Run on the actual accepted Editor stroke or on the installed consumer's deterministic field.
[[nodiscard]] bool TryReturnToBorder(const content::terrain::TerrainCookedRevision& original,
                                     const content::terrain::TerrainCookedRevision& edited,
                                     ReturnTrace& inoutTrace) noexcept;
[[nodiscard]] bool TryRunTerrainRoute(ReturnTrace& outTrace) noexcept;
} // namespace ludus::gameplay::terrain::testing
