// Tests for the local derived-data cache used by scene imports (#2986).

#include "scratch_directory.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/limits.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::content::scene_cook;

constexpr std::string_view GOLDENS = LUDUS_SCENE_GOLDENS_DIR;
constexpr std::string_view VIRTUAL_ORIGIN = "/ludus-cache-test/source";
constexpr std::string_view IMPORTER_DIGEST_A = "1111111111111111111111111111111111111111111111111111111111111111";
constexpr std::string_view IMPORTER_DIGEST_B = "2222222222222222222222222222222222222222222222222222222222222222";
constexpr std::string_view PUBLISHER_DIGEST_A = "3333333333333333333333333333333333333333333333333333333333333333";
constexpr std::string_view PUBLISHER_DIGEST_B = "4444444444444444444444444444444444444444444444444444444444444444";
constexpr std::string_view PUBLISHER_DIGEST_C = "5555555555555555555555555555555555555555555555555555555555555555";

usize gCookCalls = 0;

bool CountingCook(std::string_view source,
                  CookResult& outResult,
                  CookError& outError,
                  const Cancellation* cancelOrNull) noexcept
{
    ++gCookCalls;
    return Cook(source, outResult, outError, cancelOrNull);
}

std::string Describe(const AssetError& error)
{
    return std::string(GetAssetErrorCodeName(error.Code)) + ": " + std::string(error.Message.View());
}

std::span<const uint8> ToSpan(const Array<uint8>& bytes)
{
    return {bytes.GetData(), bytes.GetSize()};
}

std::string ToText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}

std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    REQUIRE(stream.is_open() == true);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

void WriteFile(const std::filesystem::path& path, std::string_view bytes)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    REQUIRE(stream.is_open() == true);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(stream.good() == true);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): source precedes destination, matching std::filesystem::copy.
void CopyDirectory(const std::filesystem::path& source, const std::filesystem::path& destination)
{
    std::filesystem::create_directories(destination);
    for (const std::filesystem::directory_entry& item : std::filesystem::recursive_directory_iterator(source))
    {
        const std::filesystem::path relative = std::filesystem::relative(item.path(), source);
        const std::filesystem::path target = destination / relative;
        if (item.is_directory() == true)
        {
            std::filesystem::create_directories(target);
        }
        else if (item.is_regular_file() == true)
        {
            std::filesystem::create_directories(target.parent_path());
            std::filesystem::copy_file(item.path(), target, std::filesystem::copy_options::overwrite_existing);
        }
    }
}

bool TreeContainsPathPrefix(const std::filesystem::path& root, std::string_view prefix)
{
    if (std::filesystem::exists(root) == false)
    {
        return false;
    }
    for (const std::filesystem::directory_entry& item : std::filesystem::recursive_directory_iterator(root))
    {
        const std::string relative = std::filesystem::relative(item.path(), root).generic_string();
        if (relative.starts_with(prefix) == true)
        {
            return true;
        }
    }
    return false;
}

std::filesystem::path FindSingleCacheEntryFile(const std::filesystem::path& cacheRoot, std::string_view fileName)
{
    const std::filesystem::path entries = cacheRoot / "entries";
    REQUIRE(std::filesystem::exists(entries) == true);
    std::filesystem::path found;
    usize count = 0;
    for (const std::filesystem::directory_entry& item : std::filesystem::directory_iterator(entries))
    {
        if (item.is_directory() == true)
        {
            found = item.path() / fileName;
            ++count;
        }
    }
    REQUIRE(count == 1);
    REQUIRE(std::filesystem::exists(found) == true);
    return found;
}

struct SequentialUuids final
{
    uint64 Next = 0;

    static void Generate(void* context, uint8 (&outBytes)[16]) noexcept
    {
        SequentialUuids* self = static_cast<SequentialUuids*>(context);
        const uint64 value = ++self->Next;
        for (usize i = 0; i < 16; ++i)
        {
            outBytes[i] = i < 8 ? 0 : static_cast<uint8>(value >> ((15 - i) * 8));
        }
    }
};

struct ScratchPath final
{
    std::filesystem::path Path;

    explicit ScratchPath(std::string_view prefix) : Path(ludus::scene_cook_tests::MakeScratchDirectory(prefix)) {}

    ~ScratchPath()
    {
        std::error_code ignored;
        std::filesystem::remove_all(Path, ignored);
    }

    ScratchPath(const ScratchPath&) = delete;
    ScratchPath& operator=(const ScratchPath&) = delete;
};

struct CacheFixture final
{
    ScratchPath Directory;
    std::filesystem::path Project;
    std::filesystem::path Source;
    SequentialUuids Counter;
    UuidSource Uuids{&SequentialUuids::Generate, &Counter};
    AssetOptions Options;

    CacheFixture() : Directory("ludus-scene-cache")
    {
        Project = Directory.Path / "project";
        Source = Directory.Path / "source";
        std::filesystem::create_directories(Project);
        CopyDirectory(std::filesystem::path(GOLDENS) / "source", Source);
        Options.ShouldPreserveReferenceMaterials = false;
        Options.UuidsOrNull = &Uuids;
        Options.SourceOrigin = VIRTUAL_ORIGIN;
        Options.CookOrNull = &CountingCook;
        Options.ImporterCodeDigestOverride = IMPORTER_DIGEST_A;
        Options.PublisherCodeDigestOverride = PUBLISHER_DIGEST_A;
    }

    Array<uint8> CreateEmptyLevel()
    {
        Counter.Next = 0;
        Array<uint8> level;
        AssetError error;
        INFO(Describe(error));
        REQUIRE(CreateLevel("CacheTest", Options, level, error) == true);
        return level;
    }

    [[nodiscard]] std::filesystem::path CacheRoot() const
    {
        return Project / ".cache" / "scene-imports";
    }
};

uint64 GetCacheEntryCount(const std::filesystem::path& cacheRoot)
{
    const std::filesystem::path entries = cacheRoot / "entries";
    if (std::filesystem::exists(entries) == false)
    {
        return 0;
    }
    uint64 count = 0;
    for (const std::filesystem::directory_entry& item : std::filesystem::directory_iterator(entries))
    {
        if (item.is_directory() == true)
        {
            ++count;
        }
    }
    return count;
}

void WriteMinimalGltf(const std::filesystem::path& sourceDirectory)
{
    std::filesystem::create_directories(sourceDirectory);
    constexpr std::string_view GLTF = R"({
  "asset": {"version": "2.0"},
  "scenes": [{"nodes": [0]}],
  "nodes": [{"name": "Triangle", "mesh": 0}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
  "buffers": [{"uri": "triangle.bin", "byteLength": 48}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 6}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
    {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}
  ]
})";
    const float positions[9] = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    const uint16 indices[3] = {0, 1, 2};
    std::string binary(48, '\0');
    std::memcpy(binary.data(), positions, sizeof(positions));
    std::memcpy(binary.data() + sizeof(positions), indices, sizeof(indices));
    WriteFile(sourceDirectory / "triangle.gltf", GLTF);
    WriteFile(sourceDirectory / "triangle.bin", binary);
}
} // namespace

TEST_CASE("Scene import cache skips unchanged conversion with byte-identical output", "[scene_assets][cache]")
{
    gCookCalls = 0;
    CacheFixture fixture;
    const Array<uint8> empty = fixture.CreateEmptyLevel();

    const uint64 afterCreate = fixture.Counter.Next;
    SceneImportCacheReport firstReport;
    AssetOptions firstOptions = fixture.Options;
    firstOptions.CacheReportOrNull = &firstReport;
    ImportCandidate first;
    AssetError error;
    INFO(Describe(error));
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), firstOptions, first, error) ==
        true);
    CHECK(gCookCalls == 1);
    CHECK(firstReport.Outcome == SceneImportCacheOutcome::Miss);
    CHECK(firstReport.Hits == 0);
    CHECK(firstReport.Misses == 1);
    CHECK(firstReport.CorruptEntries == 0);
    CHECK(firstReport.StoredBytes > 0);
    CHECK(firstReport.BudgetBytes == DEFAULT_IMPORT_CACHE_MAX_BYTES);
    CHECK(std::filesystem::exists(fixture.CacheRoot()) == true);

    fixture.Counter.Next = afterCreate;
    SceneImportCacheReport secondReport;
    AssetOptions secondOptions = fixture.Options;
    secondOptions.CacheReportOrNull = &secondReport;
    ImportCandidate second;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), secondOptions, second, error) ==
        true);
    CHECK(gCookCalls == 1);
    CHECK(secondReport.Outcome == SceneImportCacheOutcome::Hit);
    CHECK(secondReport.Hits == 1);
    CHECK(secondReport.Misses == 0);
    CHECK(secondReport.CorruptEntries == 0);
    CHECK(secondReport.StoredBytes == firstReport.StoredBytes);
    CHECK(ToText(second.Level) == ToText(first.Level));
    CHECK(ToText(second.Catalog) == ToText(first.Catalog));

    // Also verify default production cook path (CookOrNull == nullptr) hits and produces byte-identical output.
    CacheFixture realCold;
    CacheFixture realWarm;
    realCold.Options.CookOrNull = nullptr;
    realCold.Options.ImporterCodeDigestOverride = {};
    realCold.Options.PublisherCodeDigestOverride = {};
    realCold.Options.ShouldUseDerivedDataCache = false;
    realWarm.Options.CookOrNull = nullptr;
    realWarm.Options.ImporterCodeDigestOverride = {};
    realWarm.Options.PublisherCodeDigestOverride = {};

    const Array<uint8> coldEmpty = realCold.CreateEmptyLevel();
    const std::string coldRoot = realCold.Project.string();
    const std::string warmRoot = realWarm.Project.string();
    ImportCandidate coldCandidate;
    SceneImportCacheReport coldReport;
    realCold.Options.CacheReportOrNull = &coldReport;
    REQUIRE(
        PrepareImport(coldRoot, realCold.Source.string(), ToSpan(coldEmpty), realCold.Options, coldCandidate, error) ==
        true);
    CHECK(coldReport.Outcome == SceneImportCacheOutcome::Disabled);
    CHECK(std::filesystem::exists(realCold.CacheRoot()) == false);

    const Array<uint8> warmEmpty = realWarm.CreateEmptyLevel();
    const uint64 warmAfterCreate = realWarm.Counter.Next;
    ImportCandidate warmFirst;
    SceneImportCacheReport warmFirstReport;
    realWarm.Options.CacheReportOrNull = &warmFirstReport;
    REQUIRE(PrepareImport(warmRoot, realWarm.Source.string(), ToSpan(warmEmpty), realWarm.Options, warmFirst, error) ==
            true);
    CHECK(warmFirstReport.Outcome == SceneImportCacheOutcome::Miss);
    CHECK(ToText(warmFirst.Level) == ToText(coldCandidate.Level));
    CHECK(ToText(warmFirst.Catalog) == ToText(coldCandidate.Catalog));

    realWarm.Counter.Next = warmAfterCreate;
    ImportCandidate warmSecond;
    SceneImportCacheReport warmSecondReport;
    realWarm.Options.CacheReportOrNull = &warmSecondReport;
    REQUIRE(PrepareImport(warmRoot, realWarm.Source.string(), ToSpan(warmEmpty), realWarm.Options, warmSecond, error) ==
            true);
    CHECK(warmSecondReport.Outcome == SceneImportCacheOutcome::Hit);
    CHECK(ToText(warmSecond.Level) == ToText(coldCandidate.Level));
    CHECK(ToText(warmSecond.Catalog) == ToText(coldCandidate.Catalog));
}

TEST_CASE("Scene import cache misses on source, optional license, option, and code digest changes",
          "[scene_assets][cache]")
{
    gCookCalls = 0;
    CacheFixture fixture;
    const Array<uint8> empty = fixture.CreateEmptyLevel();
    const uint64 afterCreate = fixture.Counter.Next;
    ImportCandidate candidate;
    SceneImportCacheReport report;
    AssetError error;
    AssetOptions options = fixture.Options;
    options.CacheReportOrNull = &report;

    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    REQUIRE(gCookCalls == 1);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Unchanged entry hits.
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == 1);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // Source byte change in the entry file misses.
    const std::string originalEntry = ReadFile(fixture.Source / "scene-v4.pbrt");
    WriteFile(fixture.Source / "scene-v4.pbrt", originalEntry + "\n# cache invalidation comment\n");
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == 2);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Repeating the modified entry hits the updated entry.
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == 2);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // Newly added optional LICENSE.txt invalidates the entry that recorded it absent.
    const std::filesystem::path licensePath = fixture.Source / "LICENSE.txt";
    const bool hasLicense = std::filesystem::exists(licensePath);
    if (hasLicense == false)
    {
        WriteFile(licensePath, "Test license text\n");
        fixture.Counter.Next = afterCreate;
        REQUIRE(PrepareImport(fixture.Project.string(),
                              fixture.Source.string(),
                              ToSpan(empty),
                              options,
                              candidate,
                              error) == true);
        CHECK(gCookCalls == 3);
        CHECK(report.Outcome == SceneImportCacheOutcome::Miss);
        std::filesystem::remove(licensePath);
    }

    // Changing importer code digest misses.
    const usize beforeDigests = gCookCalls;
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_B;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == beforeDigests + 1);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Changing publisher code digest misses.
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_A;
    options.PublisherCodeDigestOverride = PUBLISHER_DIGEST_B;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == beforeDigests + 2);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Changing a canonical option misses.
    options.PublisherCodeDigestOverride = PUBLISHER_DIGEST_A;
    options.ShouldDeferApertures = true;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == beforeDigests + 3);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Changing ShouldPreserveReferenceMaterials misses.
    options.ShouldDeferApertures = false;
    options.ShouldPreserveReferenceMaterials = true;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == beforeDigests + 4);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Custom CookOrNull without ImporterCodeDigestOverride safely disables caching.
    options.ImporterCodeDigestOverride = {};
    options.ShouldPreserveReferenceMaterials = false;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(gCookCalls == beforeDigests + 5);
    CHECK(report.Outcome == SceneImportCacheOutcome::Disabled);
}

TEST_CASE("Scene import cache rejects corrupted entries and rebuilds cleanly", "[scene_assets][cache]")
{
    gCookCalls = 0;
    CacheFixture fixture;
    const Array<uint8> empty = fixture.CreateEmptyLevel();
    const uint64 afterCreate = fixture.Counter.Next;
    ImportCandidate baseline;
    SceneImportCacheReport report;
    AssetError error;
    AssetOptions options = fixture.Options;
    options.CacheReportOrNull = &report;

    REQUIRE(PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, baseline, error) ==
            true);
    REQUIRE(gCookCalls == 1);

    // 1. Byte flip in bundle.bin.
    {
        const std::filesystem::path bundlePath = FindSingleCacheEntryFile(fixture.CacheRoot(), "bundle.bin");
        std::string bytes = ReadFile(bundlePath);
        REQUIRE(bytes.empty() == false);
        bytes[0] = static_cast<char>(bytes[0] ^ 0xFF);
        WriteFile(bundlePath, bytes);
    }
    fixture.Counter.Next = afterCreate;
    ImportCandidate rebuilt;
    REQUIRE(PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, rebuilt, error) ==
            true);
    CHECK(gCookCalls == 2);
    CHECK(report.Outcome == SceneImportCacheOutcome::CorruptReplaced);
    CHECK(report.CorruptEntries == 1);
    CHECK(report.Misses == 1);
    CHECK(report.Hits == 0);
    CHECK(ToText(rebuilt.Level) == ToText(baseline.Level));
    CHECK(ToText(rebuilt.Catalog) == ToText(baseline.Catalog));

    // Subsequent import hits the repaired entry.
    fixture.Counter.Next = afterCreate;
    REQUIRE(PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, rebuilt, error) ==
            true);
    CHECK(gCookCalls == 2);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // 2. Truncated manifest.json.
    {
        const std::filesystem::path manifestPath = FindSingleCacheEntryFile(fixture.CacheRoot(), "manifest.json");
        WriteFile(manifestPath, "{");
    }
    fixture.Counter.Next = afterCreate;
    REQUIRE(PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, rebuilt, error) ==
            true);
    CHECK(gCookCalls == 3);
    CHECK(report.Outcome == SceneImportCacheOutcome::CorruptReplaced);
    CHECK(report.CorruptEntries == 1);

    // 3. Malformed meta.json.
    {
        const std::filesystem::path metaPath = FindSingleCacheEntryFile(fixture.CacheRoot(), "meta.json");
        WriteFile(metaPath, "not json");
    }
    fixture.Counter.Next = afterCreate;
    REQUIRE(PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, rebuilt, error) ==
            true);
    CHECK(gCookCalls == 4);
    CHECK(report.Outcome == SceneImportCacheOutcome::CorruptReplaced);
    CHECK(report.CorruptEntries == 1);

    // 4. Mismatched key inside meta.json.
    {
        const std::filesystem::path metaPath = FindSingleCacheEntryFile(fixture.CacheRoot(), "meta.json");
        std::string text = ReadFile(metaPath);
        const std::size_t keyPos = text.find("\"key\":\"");
        REQUIRE(keyPos != std::string::npos);
        const std::size_t digitPos = keyPos + std::string_view("\"key\":\"").size();
        text[digitPos] = text[digitPos] == '0' ? '1' : '0';
        WriteFile(metaPath, text);
    }
    fixture.Counter.Next = afterCreate;
    REQUIRE(PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, rebuilt, error) ==
            true);
    CHECK(gCookCalls == 5);
    CHECK(report.Outcome == SceneImportCacheOutcome::CorruptReplaced);
    CHECK(report.CorruptEntries == 1);
}

TEST_CASE("Runtime reopening and publish never depend on the scene import cache", "[scene_assets][cache]")
{
    CacheFixture fixture;
    fixture.Options.CookOrNull = nullptr;
    fixture.Options.ImporterCodeDigestOverride = {};
    fixture.Options.PublisherCodeDigestOverride = {};
    const Array<uint8> empty = fixture.CreateEmptyLevel();
    AssetError error;
    Array<uint8> saved;
    REQUIRE(SaveLevel(fixture.Project.string(), "levels/main.lulevel", ToSpan(empty), nullptr, saved, error) == true);

    Array<uint8> level = saved;
    SceneImportCacheReport report;
    fixture.Options.CacheReportOrNull = &report;
    REQUIRE(ImportSavedLevel(fixture.Project.string(),
                             "levels/main.lulevel",
                             fixture.Source.string(),
                             fixture.Options,
                             level,
                             error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);
    REQUIRE(std::filesystem::exists(fixture.CacheRoot()) == true);

    std::filesystem::remove_all(fixture.Project / ".cache");
    REQUIRE(std::filesystem::exists(fixture.Project / ".cache") == false);

    Array<uint8> reopened;
    REQUIRE(OpenLevel(fixture.Project.string(), "levels/main.lulevel", reopened, error) == true);
    Array<uint8> bundle;
    REQUIRE(AssembleLevel(fixture.Project.string(), ToSpan(reopened), {}, bundle, error) == true);
    const std::filesystem::path release = fixture.Directory.Path / "release";
    Array<uint8> dump;
    REQUIRE(PublishLevel(fixture.Project.string(),
                         ToSpan(reopened),
                         release.string(),
                         DumpLayout::Canonical,
                         dump,
                         error) == true);
    CHECK(std::filesystem::exists(fixture.Project / ".cache") == false);
    CHECK(TreeContainsPathPrefix(release, ".cache") == false);
}

TEST_CASE("Scene import cache enforces byte budget with LRU eviction and survives storage failures",
          "[scene_assets][cache]")
{
    gCookCalls = 0;
    CacheFixture fixture;
    const Array<uint8> empty = fixture.CreateEmptyLevel();
    const uint64 afterCreate = fixture.Counter.Next;
    const std::filesystem::path customCache = fixture.Directory.Path / "custom-cache";
    const std::string customCachePath = customCache.string();
    AssetError error;
    SceneImportCacheReport report;
    AssetOptions options = fixture.Options;
    options.DerivedDataCacheDirectory = customCachePath;
    options.CacheReportOrNull = &report;

    // Seed entry A to learn its exact payload size (distinct origins keep independent origin index slots).
    ImportCandidate candidate;
    options.SourceOrigin = "/lru/scene-a";
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_A;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    REQUIRE(report.StoredBytes > 0);
    const uint64 singleEntryBytes = report.StoredBytes;

    // Budget holds two entries (A and B) but not three.
    options.DerivedDataCacheMaxBytes = singleEntryBytes * 2 + 16;
    options.SourceOrigin = "/lru/scene-b";
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_B;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(GetCacheEntryCount(customCache) == 2);
    CHECK(report.StoredBytes <= options.DerivedDataCacheMaxBytes);

    // Touch entry A so it becomes more recently used than entry B.
    options.SourceOrigin = "/lru/scene-a";
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_A;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // Insert entry C: entry B must be evicted while A remains.
    options.SourceOrigin = "/lru/scene-c";
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_A;
    options.PublisherCodeDigestOverride = PUBLISHER_DIGEST_B;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(report.EvictedEntries >= 1);
    CHECK(report.StoredBytes <= options.DerivedDataCacheMaxBytes);
    CHECK(GetCacheEntryCount(customCache) == 2);

    // Verify entry A is still a hit after B was evicted.
    options.SourceOrigin = "/lru/scene-a";
    options.ImporterCodeDigestOverride = IMPORTER_DIGEST_A;
    options.PublisherCodeDigestOverride = PUBLISHER_DIGEST_A;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // Tiny budget skips caching without failing the import.
    options.SourceOrigin = "/lru/scene-d";
    options.DerivedDataCacheMaxBytes = 16;
    options.PublisherCodeDigestOverride = PUBLISHER_DIGEST_C;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(report.Outcome == SceneImportCacheOutcome::SkippedOverBudget);

    // Regular file at DerivedDataCacheDirectory causes SkippedStorageFailure without failing the import.
    const std::filesystem::path blockingFile = fixture.Directory.Path / "not-a-directory";
    const std::string blockingFilePath = blockingFile.string();
    WriteFile(blockingFile, "blocked");
    options.SourceOrigin = "/lru/scene-e";
    options.DerivedDataCacheDirectory = blockingFilePath;
    options.DerivedDataCacheMaxBytes = 0;
    fixture.Counter.Next = afterCreate;
    REQUIRE(
        PrepareImport(fixture.Project.string(), fixture.Source.string(), ToSpan(empty), options, candidate, error) ==
        true);
    CHECK(report.Outcome == SceneImportCacheOutcome::SkippedStorageFailure);
}

TEST_CASE("Editor import response includes import_cache metadata for non-frozen profiles", "[scene_assets][cache]")
{
    ScratchPath directory("ludus-editor-cache");
    const std::filesystem::path project = directory.Path / "project";
    const std::filesystem::path source = directory.Path / "source";
    const std::string projectRoot = project.string();
    const std::string sourceRoot = source.string();
    std::filesystem::create_directories(project);
    WriteMinimalGltf(source);

    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.ShouldPreserveReferenceMaterials = true;
    options.SourceEntry = "triangle.gltf";
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = "/editor-cache/triangle";

    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("EditorCache", options, level, error) == true);
    const uint64 afterCreate = counter.Next;

    EditorSceneRequest request;
    request.Root = projectRoot;
    request.Source = sourceRoot;
    request.Operation = EditorSceneOperation::Import;
    request.Level = ToSpan(level);

    EditorSceneResult first;
    INFO(Describe(error));
    REQUIRE(OperateEditorScene(request, options, first, error) == true);
    {
        parsing::JsonDocument document;
        parsing::ParseError parseError{};
        REQUIRE(document.Read(ToText(first.Response), parseError) == parsing::ParseStatus::Ok);
        const parsing::JsonValue cache = document.Root().Get("import_cache");
        std::string_view outcome;
        uint64 misses = 0;
        REQUIRE(cache.Get("outcome").String(outcome) == true);
        REQUIRE(cache.Get("misses").Integer(misses) == true);
        CHECK(outcome == "miss");
        CHECK(misses == 1);
    }

    counter.Next = afterCreate;
    EditorSceneResult second;
    REQUIRE(OperateEditorScene(request, options, second, error) == true);
    {
        parsing::JsonDocument document;
        parsing::ParseError parseError{};
        REQUIRE(document.Read(ToText(second.Response), parseError) == parsing::ParseStatus::Ok);
        const parsing::JsonValue cache = document.Root().Get("import_cache");
        std::string_view outcome;
        uint64 hits = 0;
        REQUIRE(cache.Get("outcome").String(outcome) == true);
        REQUIRE(cache.Get("hits").Integer(hits) == true);
        CHECK(outcome == "hit");
        CHECK(hits == 1);
    }
    CHECK(ToText(second.Catalog) == ToText(first.Catalog));
}

TEST_CASE("Scene import cache honors license precedence without recooking unselected LICENSE.md",
          "[scene_assets][cache]")
{
    ScratchPath directory("ludus-license-cache");
    const std::filesystem::path project = directory.Path / "project";
    const std::filesystem::path source = directory.Path / "source";
    const std::string projectRoot = project.string();
    const std::string sourceRoot = source.string();
    std::filesystem::create_directories(project);
    WriteMinimalGltf(source);
    WriteFile(source / "LICENSE.md", "Secondary license\n");

    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    SceneImportCacheReport report;
    AssetOptions options;
    options.ShouldPreserveReferenceMaterials = true;
    options.SourceEntry = "triangle.gltf";
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = "/license-cache/triangle";
    options.CacheReportOrNull = &report;

    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("LicenseCache", options, level, error) == true);
    const uint64 afterCreate = counter.Next;

    // Only LICENSE.md exists -> miss, then hit.
    ImportCandidate candidate;
    INFO(Describe(error));
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, candidate, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    counter.Next = afterCreate;
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, candidate, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // Adding LICENSE.txt takes precedence over LICENSE.md -> must miss.
    WriteFile(source / "LICENSE.txt", "Primary license\n");
    counter.Next = afterCreate;
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, candidate, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // With both LICENSE.txt and LICENSE.md present, the unselected LICENSE.md must not invalidate hits.
    counter.Next = afterCreate;
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, candidate, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);
}

TEST_CASE("Scene import cache misses when a previously missing texture appears", "[scene_assets][cache]")
{
    ScratchPath directory("ludus-missing-tex-cache");
    const std::filesystem::path project = directory.Path / "project";
    const std::filesystem::path source = directory.Path / "source";
    const std::string projectRoot = project.string();
    const std::string sourceRoot = source.string();
    std::filesystem::create_directories(project);
    std::filesystem::create_directories(source);

    constexpr std::string_view GLTF = R"({
  "asset": {"version": "2.0"},
  "scenes": [{"nodes": [0]}],
  "nodes": [{"name": "Textured", "mesh": 0}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1}, "indices": 2, "material": 0}]}],
  "materials": [{"name": "Mat", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
  "textures": [{"source": 0}],
  "images": [{"uri": "missing_albedo.png"}],
  "buffers": [{"uri": "quad.bin", "byteLength": 72}],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 24},
    {"buffer": 0, "byteOffset": 60, "byteLength": 6}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC2"},
    {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"}
  ]
})";
    const float positions[9] = {0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    const float uvs[6] = {0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 1.0F};
    const uint16 indices[3] = {0, 1, 2};
    std::string binary(72, '\0');
    std::memcpy(binary.data(), positions, sizeof(positions));
    std::memcpy(binary.data() + sizeof(positions), uvs, sizeof(uvs));
    std::memcpy(binary.data() + sizeof(positions) + sizeof(uvs), indices, sizeof(indices));
    WriteFile(source / "scene.gltf", GLTF);
    WriteFile(source / "quad.bin", binary);

    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    SceneImportCacheReport report;
    AssetOptions options;
    options.ShouldPreserveReferenceMaterials = true;
    options.SourceEntry = "scene.gltf";
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = "/missing-tex-cache/scene";
    options.CacheReportOrNull = &report;

    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("MissingTexCache", options, level, error) == true);
    const uint64 afterCreate = counter.Next;

    ImportCandidate fallbackFirst;
    INFO(Describe(error));
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, fallbackFirst, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // While the texture remains missing, repeating the import hits.
    counter.Next = afterCreate;
    ImportCandidate fallbackSecond;
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, fallbackSecond, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);

    // Provide a valid 1x1 white RGBA PNG for missing_albedo.png -> must miss and recook.
    constexpr unsigned char WHITE_PNG[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
        0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0, 0x1F, 0x00, 0x05, 0x00, 0x01, 0xFF,
        0x89, 0x99, 0x3D, 0x1D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
    WriteFile(source / "missing_albedo.png",
              std::string_view(reinterpret_cast<const char*>(WHITE_PNG), sizeof(WHITE_PNG)));

    counter.Next = afterCreate;
    ImportCandidate restored;
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, restored, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Miss);

    // Repeating after restoration hits the updated entry.
    counter.Next = afterCreate;
    REQUIRE(PrepareImport(projectRoot, sourceRoot, ToSpan(level), options, restored, error) == true);
    CHECK(report.Outcome == SceneImportCacheOutcome::Hit);
}
