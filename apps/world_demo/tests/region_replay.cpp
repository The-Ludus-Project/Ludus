// The regional cook and its cooked consumer in separate processes, sharing a persistent stage cache:
//   serial   Cook the edited region with the serial baseline and save its manifest as the reference.
//   publish  Cook and publish the first revision.
//   stop     Cook the edited region and exit after the first tile's products reach the cache.
//   resume   Load the first revision, finish the edit from the cache, publish and compare with the reference.
//   play     Load the published tiles in both residency orders and walk the road.
// Thanks to Diomidis Spinellis, "Engineering Data Processing Workflows", IEEE Software 41(4), 2024, pp. 25-29,
// "Split Data and Tasks", https://doi.org/10.1109/MS.2024.3385665, for keeping the products of small steps in files so
// that a failed run continues from the last good one. Ludus decides what is good from content digests, not from files
// that happen to exist.

#include "region/crossing.h"
#include "region/region_world.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/storage/file_generation_cache.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace
{
using namespace ludus::world_demo::region;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;
namespace content = ludus::content;

LUDUS_DEFINE_LOG_CATEGORY(LOG_REGION, "RegionReplay");

constexpr int ARGUMENT_COUNT = 3;
constexpr std::string_view PUBLISHED = "region.manifest";
constexpr std::string_view REFERENCE = "region-serial.manifest";
constexpr usize MAX_MANIFEST_BYTES = 1024;
/// Two surveys, the agreement, the lots, the assignments and the first tile's ports, route and product.
constexpr uint32 STAGES_BEFORE_STOP = 8;
/// The second tile's ports, route and product.
constexpr uint32 STAGES_AFTER_STOP = 3;

/// The stage cache and the content-addressed tile products live in two directories below the root.
struct Storage final
{
    std::string_view Root;
    FileGenerationCacheStore Cache;
    FileGenerationCacheStore Tiles;

    [[nodiscard]] static bool
    TryOpenBelow(std::string_view root, std::string_view name, FileGenerationCacheStore& outStore) noexcept
    {
        using ludus::foundation::StringStatus;
        ludus::foundation::StaticString<content::MAX_ROOT_BYTES> path;
        return path.TryAssign(root) == StringStatus::Ok && path.TryAppend(name) == StringStatus::Ok &&
               outStore.TryOpen(path.GetView(), MAX_REGION_TILE_BYTES) == true;
    }
    [[nodiscard]] bool TryOpen(std::string_view root) noexcept
    {
        Root = root;
        return TryOpenBelow(root, "/region-cache", Cache) == true && TryOpenBelow(root, "/region-tiles", Tiles) == true;
    }
};

/// The edited revision differs from the first in every stage: another detour, crossing and frontage.
bool Prepare(Crossing& outDraft, bool isEdited) noexcept
{
    if (outDraft.Prepare() == false)
    {
        return false;
    }
    if (isEdited == true)
    {
        outDraft.CloseWestSegment();
        outDraft.CloseNearCrossingFromEast();
        outDraft.Input.Rule.MinimumFrontage = WIDE_FRONTAGE;
    }
    return true;
}

bool TryBegin(RegionPlanner& inoutPlanner, const Crossing& draft) noexcept
{
    bool isBegun = inoutPlanner.TryBegin(draft.Input) == GenerationStatus::Success;
    for (const terrain::TerrainTile& tile : draft.Tiles)
    {
        isBegun = isBegun == true && inoutPlanner.TryArrive(tile) == GenerationStatus::Success;
    }
    return isBegun;
}

RegionProgress Finish(RegionPlanner& inoutPlanner) noexcept
{
    RegionProgress progress = inoutPlanner.GetProgress();
    while (progress == RegionProgress::Working)
    {
        progress = inoutPlanner.Step();
    }
    return progress;
}

/// Forget a revision's stages, so a rerun of the fixture starts cold.
bool TryForget(Storage& inoutStorage, bool isEdited) noexcept
{
    Crossing draft;
    MemoryGenerationCacheStore memory(CACHE_LIMITS);
    RegionPlanner planner(memory);
    if (Prepare(draft, isEdited) == false || TryBegin(planner, draft) == false ||
        Finish(planner) != RegionProgress::Ready)
    {
        return false;
    }
    for (const GenerationStageRecord& record : planner.GetTrace().GetRecords())
    {
        inoutStorage.Cache.Remove(record.Key);
    }
    return true;
}

/// Release builds compile information logs out, so nothing reads the reported values there.
void Report([[maybe_unused]] const char* mode, const RegionPlanner& planner) noexcept
{
    [[maybe_unused]] const RegionWork& work = planner.GetPreview().Work;
    LUDUS_LOG_INFO(LOG_REGION,
                   "{}: performed {} stages, reused {}, settled {} states",
                   mode,
                   work.Executed,
                   work.Reused,
                   work.SettledStates);
    for ([[maybe_unused]] const GenerationStageRecord& record : planner.GetTrace().GetRecords())
    {
        LUDUS_LOG_INFO(LOG_REGION,
                       "{}: scope {} stage {} {}",
                       mode,
                       record.Scope,
                       record.Stage,
                       record.Outcome == GenerationStageOutcome::CacheHit ? "reused" : "performed");
    }
}

bool TrySaveFile(std::string_view root, std::string_view name, BorrowedView<const uint8> bytes) noexcept
{
    content::Bytes existing;
    const content::Status status = content::ReadFile(root, name, MAX_MANIFEST_BYTES, existing);
    const GenerationDigest expected = content::Hash(existing.Data());
    return content::SaveFile(root,
                             name,
                             {bytes.GetDataOrNull(), bytes.GetSize()},
                             status == content::Status::Ok ? &expected : nullptr) == content::Status::Ok;
}

/// Store every tile under its digest, then name them in the manifest. A reader never sees part of a revision.
bool TryPublish(Storage& inoutStorage, const RegionPlan& plan) noexcept
{
    const Manifest manifest = MakeManifest(plan);
    for (usize i = 0; i < plan.Products.GetSize(); ++i)
    {
        if (inoutStorage.Tiles.TryWrite(manifest.Tiles[i], plan.Products[i]) == false)
        {
            return false;
        }
    }
    Array<uint8> bytes;
    return TryWriteManifest(manifest, bytes) == true && TrySaveFile(inoutStorage.Root, PUBLISHED, bytes) == true;
}

bool TryLoadPublished(Storage& inoutStorage,
                      Manifest& outManifest,
                      StaticArray<Array<uint8>, TILE_COUNT>& outTiles) noexcept
{
    content::Bytes bytes;
    if (content::ReadFile(inoutStorage.Root, PUBLISHED, MAX_MANIFEST_BYTES, bytes) != content::Status::Ok ||
        TryReadManifest({bytes.Data().data(), bytes.Data().size()}, outManifest) == false ||
        outManifest.TileCount != TILE_COUNT)
    {
        return false;
    }
    for (usize i = 0; i < TILE_COUNT; ++i)
    {
        if (inoutStorage.Tiles.TryRead(outManifest.Tiles[i], outTiles[i]) != GenerationStoreRead::Found)
        {
            return false;
        }
    }
    return true;
}

bool TryWalk(RegionWorld& inoutWorld, BorrowedView<const uint8> bytes) noexcept
{
    RegionTile tile;
    if (TryDecodeRegionTile(bytes, tile) == false)
    {
        return false;
    }
    for (const PlanPoint point : tile.Route)
    {
        if (point != START && inoutWorld.TryMove(point) == false)
        {
            return false;
        }
    }
    return true;
}

/// Load both residency orders, walk to the goal and check the landmark's lot.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the crossing, then the lot.
bool Play(Storage& inoutStorage, uint16 crossing, uint16 landmarkLot) noexcept
{
    Manifest manifest;
    StaticArray<Array<uint8>, TILE_COUNT> tiles;
    if (TryLoadPublished(inoutStorage, manifest, tiles) == false)
    {
        return false;
    }
    const uint16 row = crossing == NEAR_CROSSING ? NEAR_ROW : FAR_ROW;
    for (usize first = 0; first < TILE_COUNT; ++first)
    {
        RegionWorld world;
        if (world.TryOpen(manifest, START) == false || world.TryLoadTile(tiles[first]) == false)
        {
            return false;
        }
        if (first == 0)
        {
            // Reach the boundary while the neighbor is absent.
            if (TryWalk(world, tiles[0]) == false || world.GetPlayer() != PlanPoint{TILE_EDGE - 1, row} ||
                world.TryMove({TILE_EDGE, row}) == true || world.TryLoadTile(tiles[1]) == false)
            {
                return false;
            }
        }
        else if (world.TryLoadTile(tiles[0]) == false || TryWalk(world, tiles[0]) == false)
        {
            return false;
        }
        const Placement* const lotOrNull = world.FindLot(landmarkLot);
        if (TryWalk(world, tiles[1]) == false || world.GetPlayer() != GOAL || lotOrNull == nullptr ||
            lotOrNull->Assignment != LANDMARK || lotOrNull->Style != LANDMARK_STYLE)
        {
            return false;
        }
    }
    return true;
}

bool CookSerial(Storage& inoutStorage) noexcept
{
    Crossing draft;
    RegionPlan plan;
    if (Prepare(draft, true) == false ||
        TryPlanRegionSerial(draft.Input, draft.Tiles, plan) != GenerationStatus::Success)
    {
        return false;
    }
    Array<uint8> bytes;
    return TryWriteManifest(MakeManifest(plan), bytes) == true &&
           TrySaveFile(inoutStorage.Root, REFERENCE, bytes) == true;
}

bool CookFirst(Storage& inoutStorage) noexcept
{
    Crossing draft;
    RegionPlanner planner(inoutStorage.Cache);
    if (TryForget(inoutStorage, false) == false || TryForget(inoutStorage, true) == false ||
        Prepare(draft, false) == false || TryBegin(planner, draft) == false || Finish(planner) != RegionProgress::Ready)
    {
        return false;
    }
    Report("publish", planner);
    return TryPublish(inoutStorage, planner.GetPreview()) == true && Play(inoutStorage, NEAR_CROSSING, CORNER_LOT);
}

bool StopAfterFirstTile(Storage& inoutStorage) noexcept
{
    Crossing draft;
    RegionPlanner planner(inoutStorage.Cache);
    if (Prepare(draft, true) == false || TryBegin(planner, draft) == false)
    {
        return false;
    }
    while (planner.GetPreview().Tiles.IsEmpty() == true)
    {
        if (planner.Step() != RegionProgress::Working)
        {
            return false;
        }
    }
    Report("stop", planner);
    // The process ends here with an unpublished candidate.
    return planner.GetPreview().Work.Executed == STAGES_BEFORE_STOP &&
           planner.TryPublish(planner.GetRevision()) == GenerationStatus::NotReady;
}

bool Resume(Storage& inoutStorage) noexcept
{
    // The first revision is still complete and playable.
    if (Play(inoutStorage, NEAR_CROSSING, CORNER_LOT) == false)
    {
        return false;
    }
    Crossing draft;
    RegionPlanner planner(inoutStorage.Cache);
    if (Prepare(draft, true) == false || TryBegin(planner, draft) == false || Finish(planner) != RegionProgress::Ready)
    {
        return false;
    }
    Report("resume", planner);
    const RegionWork& work = planner.GetPreview().Work;
    if (work.Reused != STAGES_BEFORE_STOP || work.Executed != STAGES_AFTER_STOP ||
        TryPublish(inoutStorage, planner.GetPreview()) == false)
    {
        return false;
    }
    content::Bytes published;
    content::Bytes reference;
    return content::ReadFile(inoutStorage.Root, PUBLISHED, MAX_MANIFEST_BYTES, published) == content::Status::Ok &&
           content::ReadFile(inoutStorage.Root, REFERENCE, MAX_MANIFEST_BYTES, reference) == content::Status::Ok &&
           content::Hash(published.Data()) == content::Hash(reference.Data());
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): as on the command line.
bool Run(std::string_view mode, std::string_view root) noexcept
{
    Storage storage;
    if (storage.TryOpen(root) == false)
    {
        return false;
    }
    if (mode == "serial")
    {
        return CookSerial(storage);
    }
    if (mode == "publish")
    {
        return CookFirst(storage);
    }
    if (mode == "stop")
    {
        return StopAfterFirstTile(storage);
    }
    if (mode == "resume")
    {
        return Resume(storage);
    }
    return mode == "play" && Play(storage, FAR_CROSSING, WIDE_CORNER_LOT) == true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != ARGUMENT_COUNT)
    {
        return 1;
    }
    ludus::foundation::logging::LogConfig config;
    config.EnableDebugger = false;
    config.EnableFile = false;
    ludus::foundation::logging::LogSystem::Initialize(config);
    const bool isOk = Run(arguments[1], arguments[2]);
    if (isOk == false)
    {
        LUDUS_LOG_ERROR(LOG_REGION, "The {} step failed", arguments[1]);
    }
    ludus::foundation::logging::LogSystem::Shutdown();
    return isOk == true ? 0 : 1;
}
