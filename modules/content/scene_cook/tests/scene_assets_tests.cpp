// Golden and behaviour tests for the native scene asset catalog (scene_assets.py port).

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/limits.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/runtime/resources/scene.h>

#include "python_json.h"
#include "scratch_directory.h"
#include "uuid.h"

#include <ludus/foundation/parsing/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace content = ludus::content;
namespace detail = ludus::content::scene_cook::detail;
using namespace ludus::content::scene_cook;

constexpr std::string_view GOLDENS = LUDUS_SCENE_GOLDENS_DIR;
constexpr std::string_view VIRTUAL_ORIGIN = "/ludus-golden/source";

std::string ToText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}

std::span<const uint8> ToSpan(const Array<uint8>& bytes)
{
    return {bytes.GetData(), bytes.GetSize()};
}

std::span<const uint8> ToSpan(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

std::string HexOf(std::string_view data)
{
    static constexpr char HEX[] = "0123456789abcdef";
    const content::Digest digest = content::Hash(ToSpan(data));
    std::string text;
    for (const uint8 value : digest.Data)
    {
        text += HEX[value >> 4];
        text += HEX[value & 0xf];
    }
    return text;
}

std::string ReadWhole(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

struct GoldenRecord
{
    std::string Sha256;
    uint64 Bytes = 0;
    bool IsInline = false;
};

/// expected/goldens.json "outputs".
std::map<std::string, GoldenRecord> ReadGoldenOutputs()
{
    const std::string text = ReadWhole(std::filesystem::path(GOLDENS) / "expected/goldens.json");
    parsing::JsonDocument document;
    parsing::ParseError error{};
    parsing::JsonLimits limits;
    limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
    limits.MaxInputBytes = usize{16} << 20;
    limits.MaxDepth = 64;
    REQUIRE(document.Read(text, error, limits) == parsing::ParseStatus::Ok);
    const parsing::JsonValue outputs = document.Root().Get("outputs");
    std::map<std::string, GoldenRecord> records;
    for (usize i = 0; i < outputs.MemberCount(); ++i)
    {
        std::string_view name;
        parsing::JsonValue value;
        REQUIRE(outputs.MemberAt(i, name, value));
        GoldenRecord record;
        std::string_view sha;
        REQUIRE(value.Get("sha256").String(sha));
        REQUIRE(value.Get("bytes").Integer(record.Bytes));
        REQUIRE(value.Get("inline").Boolean(record.IsInline));
        record.Sha256 = std::string(sha);
        records.emplace(std::string(name), record);
    }
    return records;
}

/// Compare one produced file with its golden record and, when inline, its stored bytes.
void CheckGolden(const std::map<std::string, GoldenRecord>& goldens, const std::string& name, const std::string& data)
{
    INFO(name);
    const std::map<std::string, GoldenRecord>::const_iterator found = goldens.find(name);
    REQUIRE(found != goldens.end());
    CHECK(data.size() == found->second.Bytes);
    CHECK(HexOf(data) == found->second.Sha256);
    if (found->second.IsInline == true)
    {
        CHECK(data == ReadWhole(std::filesystem::path(GOLDENS) / "expected/files" / name));
    }
}

/// Every regular file below root, as capture.py's tree() listed them.
std::map<std::string, std::string> ReadTree(const std::filesystem::path& root, bool shouldIgnoreCache = false)
{
    std::map<std::string, std::string> files;
    for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(root))
    {
        if (entry.is_regular_file())
        {
            const std::string relative = entry.path().lexically_relative(root).generic_string();
            if (shouldIgnoreCache == true && (relative == ".cache" || relative.starts_with(".cache/")))
            {
                continue;
            }
            files.emplace(relative, ReadWhole(entry.path()));
        }
    }
    return files;
}

/// uuid.UUID(int=n) for n = 1, 2, ... in call order.
struct SequentialUuids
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

/// Controlled entropy: bytes 0, 1, 2, ... in request order, failing every request
/// after AllowedCalls successful ones.
struct CountingEntropy
{
    usize AllowedCalls = ~usize{0};
    usize Calls = 0;
    uint8 Next = 0;

    static bool Fill(void* contextOrNull, uint8* outBytes, usize size) noexcept
    {
        CountingEntropy* self = static_cast<CountingEntropy*>(contextOrNull);
        ++self->Calls;
        if (self->Calls > self->AllowedCalls)
        {
            return false;
        }
        for (usize i = 0; i < size; ++i)
        {
            outBytes[i] = self->Next++;
        }
        return true;
    }

    [[nodiscard]] identity::EntropySource GetSource() noexcept
    {
        return identity::EntropySource{ .FillBytesOrNull = &Fill, .ContextOrNull = this };
    }
};

std::filesystem::path MakeWorkDirectory()
{
    return ludus::scene_cook_tests::MakeScratchDirectory("ludus-scene-assets");
}

std::string Describe(const AssetError& error)
{
    return std::string(GetAssetErrorCodeName(error.Code)) + ": " + std::string(error.Message.View());
}

/// A project with one imported and saved level, using the golden normalisation.
struct GoldenProject
{
    std::filesystem::path Work = MakeWorkDirectory();
    std::filesystem::path Project = Work / "project";
    std::string Source = std::string(GOLDENS) + "/source";
    SequentialUuids Counter;
    UuidSource Uuids{&SequentialUuids::Generate, &Counter};
    AssetOptions Options;
    Array<uint8> Level;
    Array<uint8> Saved;

    GoldenProject()
    {
        Options.ShouldPreserveReferenceMaterials = false;
        Options.UuidsOrNull = &Uuids;
        Options.SourceOrigin = VIRTUAL_ORIGIN;
        std::filesystem::create_directories(Project);
        AssetError error;
        Array<uint8> empty;
        REQUIRE(CreateLevel("Golden", Options, empty, error));
        const bool isImported = ImportScene(Project.string(), Source, ToSpan(empty), Options, Level, error);
        INFO(Describe(error));
        REQUIRE(isImported == true);
        REQUIRE(SaveLevel(Project.string(), "scenes/main.lulevel", ToSpan(Level), nullptr, Saved, error));
    }

    ~GoldenProject()
    {
        std::error_code ignored;
        std::filesystem::remove_all(Work, ignored);
    }
};
} // namespace

TEST_CASE("SHA-1 and uuid5 match hashlib and the uuid module", "[scene_assets]")
{
    const auto sha1 = [](std::string_view text) {
        uint8 digest[20]{};
        detail::ComputeSha1(ToSpan(text), digest);
        static constexpr char HEX[] = "0123456789abcdef";
        std::string hex;
        for (const uint8 value : digest)
        {
            hex += HEX[value >> 4];
            hex += HEX[value & 0xf];
        }
        return hex;
    };
    CHECK(sha1("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(sha1(std::string(55, 'a')) == "c1c8bbdc22796e28c0e15163d20899b65621d65a");
    CHECK(sha1(std::string(56, 'a')) == "c2db330f6083854c99d4b5bfb6e8f29f201be699");
    CHECK(sha1(std::string(1000, 'a')) == "291e9a6c66994949b57ba5e650361e98fc36b1ba");

    detail::Uuid space;
    space.Bytes[15] = 2;
    detail::Uuid named;
    REQUIRE(detail::MakeNameUuid(space, "mesh/0", named));
    Array<uint8> text;
    detail::ByteWriter writer(text);
    detail::AppendUuid(writer, named);
    CHECK(ToText(text) == "312d1234-1ad2-5894-9ef8-dc2bfad15547");
}

TEST_CASE("uuid.UUID() string forms are accepted as Python accepts them", "[scene_assets]")
{
    detail::Uuid value;
    CHECK(detail::ParseUuid("00000000-0000-0000-0000-00000000000a", value));
    CHECK(value.Bytes[15] == 0x0a);
    CHECK(detail::ParseUuid("urn:uuid:{00000000-0000-0000-0000-00000000000A}", value));
    CHECK(detail::ParseUuid("0000000000000000000000000000000a", value));
    CHECK_FALSE(detail::ParseUuid("00000000-0000-0000-0000-00000000000", value));
    CHECK_FALSE(detail::ParseUuid("g0000000-0000-0000-0000-00000000000a", value));
    CHECK_FALSE(detail::ParseUuid("", value));
}

TEST_CASE("Python json round trip keeps ints, floats, order and escapes", "[scene_assets]")
{
    detail::JsonTree tree;
    detail::JsonIndex root = detail::NO_JSON_NODE;
    content::MessageText message;
    const std::string_view input = R"({"b":[1,1.0,-0.0,2.5e-3,"\ud800x\u00e9",true,null],"a":{}, "c":"é"})";
    REQUIRE(detail::ParsePythonJson(ToSpan(input), tree, root, message));
    Array<uint8> output;
    REQUIRE(detail::WriteCanonicalJson(tree, root, output));
    CHECK(ToText(output) == "{\"a\":{},\"b\":[1,1.0,-0.0,0.0025,\"\\ud800x\\u00e9\",true,null],\"c\":\"\\u00e9\"}\n");
    CHECK(tree.GetKey(root, 0) == "b");

    detail::JsonTree duplicate;
    CHECK_FALSE(detail::ParsePythonJson(ToSpan(std::string_view(R"({"a":1,"a":2})")), duplicate, root, message));
    CHECK(message.View() == "Duplicate JSON field: a");

    detail::JsonTree special;
    REQUIRE(detail::ParsePythonJson(ToSpan(std::string_view("[NaN, Infinity]")), special, root, message));
    CHECK_FALSE(detail::WriteCanonicalJson(special, root, output));
}

TEST_CASE("Python json indexes large objects and still reports the first duplicate key", "[scene_assets]")
{
    // A catalog's artifact table has one member per artifact; parsing indexes such objects instead of scanning them.
    constexpr usize MEMBER_COUNT = 300;
    std::string input = "{";
    for (usize i = 0; i < MEMBER_COUNT; ++i)
    {
        input += (i == 0 ? "\"k" : ",\"k") + std::to_string(i) + "\":" + std::to_string(i);
    }
    const std::string unique = input + "}";
    detail::JsonTree tree;
    detail::JsonIndex root = detail::NO_JSON_NODE;
    content::MessageText message;
    REQUIRE(detail::ParsePythonJson(ToSpan(std::string_view(unique)), tree, root, message));
    REQUIRE(tree.GetCount(root) == MEMBER_COUNT);
    for (usize i = 0; i < MEMBER_COUNT; ++i)
    {
        const std::string key = "k" + std::to_string(i);
        CHECK(tree.GetKey(root, i) == key);
        CHECK(tree.GetNode(tree.GetMember(root, key)).Integer == static_cast<int64>(i));
    }

    // Duplicates past and before the indexing threshold are both found; the first repeated key is reported even
    // when another member repeats later.
    for (const usize repeated : {usize{3}, usize{17}, MEMBER_COUNT - 1})
    {
        const std::string duplicate =
            input + ",\"k" + std::to_string(repeated) + "\":0,\"k" + std::to_string(MEMBER_COUNT / 2) + "\":0}";
        detail::JsonTree failed;
        CHECK_FALSE(detail::ParsePythonJson(ToSpan(std::string_view(duplicate)), failed, root, message));
        CHECK(std::string(message.View()) == "Duplicate JSON field: k" + std::to_string(repeated));
    }
}

TEST_CASE("New levels match the reference document", "[scene_assets]")
{
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    Array<uint8> level;
    AssetError error;
    REQUIRE(CreateLevel("Golden", options, level, error));
    CHECK(ToText(level) ==
          "{\"camera\":{\"eye\":[0,0,3],\"fov\":1.0471975511965976,\"target\":[0,0,0],\"up\":[0,1,0]},"
          "\"id\":\"00000000-0000-0000-0000-000000000001\",\"imports\":[],\"name\":\"Golden\",\"objects\":[],"
          "\"profile\":\"resident-reference-v1\",\"version\":1}\n");
    CHECK(ValidateLevel(ToSpan(level), error));
}

TEST_CASE("New identities are FoundationIdentity UUIDv4 values from the injected entropy", "[scene_assets]")
{
    CountingEntropy entropy;
    const identity::EntropySource entropySource = entropy.GetSource();
    AssetOptions options;
    options.EntropyOrNull = &entropySource;
    Array<uint8> level;
    AssetError error;
    REQUIRE(CreateLevel("Fresh", options, level, error));
    CHECK(entropy.Calls == 1);
    // Bytes 00..0f with the version nibble (byte 6) and variant bits (byte 8) applied.
    CHECK(ToText(level).find("\"id\":\"00010203-0405-4607-8809-0a0b0c0d0e0f\"") != std::string::npos);
    CHECK(ValidateLevel(ToSpan(level), error));
}

TEST_CASE("Entropy failure propagates without partial output", "[scene_assets]")
{
    SECTION("CreateLevel keeps its output when no source is supplied or the source fails")
    {
        CountingEntropy entropy;
        const identity::EntropySource entropySource = entropy.GetSource();
        AssetOptions options;
        options.EntropyOrNull = &entropySource;
        Array<uint8> level;
        AssetError error;
        REQUIRE(CreateLevel("Kept", options, level, error));
        const std::string before = ToText(level);

        AssetOptions missing;
        CHECK_FALSE(CreateLevel("Missing", missing, level, error));
        CHECK(error.Code == AssetErrorCode::MissingTools);
        CHECK(error.Message.View() == "No entropy source for UUIDs");
        CHECK(ToText(level) == before);

        entropy.AllowedCalls = entropy.Calls;
        error = AssetError{};
        CHECK_FALSE(CreateLevel("Failing", options, level, error));
        CHECK(error.Code == AssetErrorCode::MissingTools);
        CHECK(entropy.Calls == 2);
        CHECK(ToText(level) == before);
    }

    SECTION("Import fails at the namespace or at an object UUID and publishes nothing")
    {
        GoldenProject golden;
        const std::string before = ReadWhole(golden.Project / "assets/catalog.json");
        // Zero successful requests fail the import namespace; one fails the first object UUID.
        for (const usize allowedCalls : {usize{0}, usize{1}})
        {
            INFO(allowedCalls);
            CountingEntropy entropy;
            entropy.AllowedCalls = allowedCalls;
            const identity::EntropySource entropySource = entropy.GetSource();
            AssetOptions options = golden.Options;
            options.UuidsOrNull = nullptr;
            options.EntropyOrNull = &entropySource;
            AssetError error;
            Array<uint8> level;
            CHECK_FALSE(
                ImportScene(golden.Project.string(), golden.Source, ToSpan(golden.Level), options, level, error));
            CHECK(error.Code == AssetErrorCode::MissingTools);
            CHECK(entropy.Calls == allowedCalls + 1);
            CHECK(level.GetSize() == 0);
            CHECK(ReadWhole(golden.Project / "assets/catalog.json") == before);
        }
    }
}

TEST_CASE("Scene asset pipeline is byte-identical to the Python goldens", "[scene_assets][goldens]")
{
    const std::map<std::string, GoldenRecord> goldens = ReadGoldenOutputs();
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetError error;

    Array<uint8> reopened;
    REQUIRE(OpenLevel(root, "scenes/main.lulevel", reopened, error));
    CHECK(ToText(reopened) == ToText(golden.Level));

    // A second import of the same origin must reuse logical identities.
    Array<uint8> second;
    Array<uint8> secondImported;
    Array<uint8> secondSaved;
    REQUIRE(CreateLevel("Second", golden.Options, second, error));
    REQUIRE(ImportScene(root, golden.Source, ToSpan(second), golden.Options, secondImported, error));
    REQUIRE(SaveLevel(root, "scenes/second.lulevel", ToSpan(secondImported), nullptr, secondSaved, error));

    Array<uint8> bundle;
    Array<uint8> dump;
    Array<uint8> published;
    REQUIRE(AssembleLevel(root, ToSpan(golden.Level), {}, bundle, error));
    REQUIRE(DumpLevel(root, ToSpan(golden.Level), {}, DumpLayout::Canonical, dump, error));
    const std::filesystem::path release = golden.Work / "release";
    const bool isPublished =
        PublishLevel(root, ToSpan(golden.Level), release.string(), DumpLayout::Canonical, published, error);
    INFO(Describe(error));
    REQUIRE(isPublished == true);
    CHECK(ToText(published) == ToText(dump));

    CheckGolden(goldens, "saved/main.lulevel", ToText(golden.Saved));
    CheckGolden(goldens, "assemble/main.luscn", ToText(bundle));
    CheckGolden(goldens, "dump/main.json", ToText(dump));
    usize expectedProject = 0;
    usize expectedRelease = 0;
    for (const std::pair<const std::string, GoldenRecord>& item : goldens)
    {
        const std::string& name = item.first;
        expectedProject += name.starts_with("project/") ? 1 : 0;
        expectedRelease += name.starts_with("release/") ? 1 : 0;
    }
    const std::map<std::string, std::string> project = ReadTree(golden.Project, true);
    const std::map<std::string, std::string> releaseFiles = ReadTree(release);
    CHECK(project.size() == expectedProject);
    CHECK(releaseFiles.size() == expectedRelease);
    for (const std::pair<const std::string, std::string>& item : project)
    {
        CheckGolden(goldens, "project/" + item.first, item.second);
    }
    for (const std::pair<const std::string, std::string>& item : releaseFiles)
    {
        CheckGolden(goldens, "release/" + item.first, item.second);
    }
}

TEST_CASE("Saving refuses to overwrite changed or unexpected levels", "[scene_assets]")
{
    GoldenProject golden;
    AssetError error;
    Array<uint8> saved;
    CHECK_FALSE(SaveLevel(golden.Project.string(), "scenes/main.lulevel", ToSpan(golden.Level), nullptr, saved, error));
    CHECK(error.Code == AssetErrorCode::Conflict);
    CHECK(SaveLevel(golden.Project.string(), "scenes/main.lulevel", ToSpan(golden.Level), &golden.Saved, saved, error));
    CHECK_FALSE(SaveLevel(golden.Project.string(), "scenes/main.json", ToSpan(golden.Level), nullptr, saved, error));
    CHECK(error.Message.View() == "Levels use the .lulevel extension");
    CHECK_FALSE(SaveLevel(golden.Project.string(), "../escape.lulevel", ToSpan(golden.Level), nullptr, saved, error));
    CHECK(error.Message.View() == "Project asset path must be relative and contained");
}

TEST_CASE("Corrupt artifacts and existing release directories are rejected", "[scene_assets]")
{
    GoldenProject golden;
    AssetError error;
    Array<uint8> dump;
    const std::filesystem::path release = golden.Work / "release";
    std::filesystem::create_directories(release);
    CHECK_FALSE(PublishLevel(golden.Project.string(),
                             ToSpan(golden.Level),
                             release.string(),
                             DumpLayout::Canonical,
                             dump,
                             error));
    CHECK(error.Code == AssetErrorCode::DestinationExists);

    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(golden.Project / "assets/objects"))
    {
        if (entry.file_size() < 100)
        {
            std::filesystem::permissions(entry.path(),
                                         std::filesystem::perms::owner_write,
                                         std::filesystem::perm_options::add);
            std::ofstream(entry.path(), std::ios::binary | std::ios::app) << "x";
            break;
        }
    }
    Array<uint8> level;
    CHECK_FALSE(OpenLevel(golden.Project.string(), "scenes/main.lulevel", level, error));
    CHECK(error.Code == AssetErrorCode::AssetCorrupt);
}

TEST_CASE("Saved-level import publishes the catalog and level together", "[scene_assets]")
{
    GoldenProject golden;
    AssetError error;
    Array<uint8> imported;
    // Reimporting the same origin reuses identities; the new objects receive fresh UUIDs.
    REQUIRE(ImportSavedLevel(golden.Project.string(),
                             "scenes/main.lulevel",
                             golden.Source,
                             golden.Options,
                             imported,
                             error));
    Array<uint8> reopened;
    REQUIRE(OpenLevel(golden.Project.string(), "scenes/main.lulevel", reopened, error));
    CHECK(ToText(reopened) == ToText(imported));
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(golden.Project / "scenes"))
    {
        CHECK(entry.path().filename().string().starts_with(".scene-import-") == false);
    }
}

TEST_CASE("Import cancellation leaves the published catalog untouched", "[scene_assets]")
{
    GoldenProject golden;
    const std::string before = ReadWhole(golden.Project / "assets/catalog.json");
    Cancellation cancellation;
    cancellation.Requested = [](void*) noexcept { return true; };
    AssetOptions options = golden.Options;
    options.CancelOrNull = &cancellation;
    AssetError error;
    Array<uint8> level;
    CHECK_FALSE(ImportScene(golden.Project.string(), golden.Source, ToSpan(golden.Level), options, level, error));
    CHECK(error.Code == AssetErrorCode::InstallCancelled);
    CHECK(ReadWhole(golden.Project / "assets/catalog.json") == before);
}

TEST_CASE("Prepared candidates are rejected after a concurrent catalog change", "[scene_assets]")
{
    GoldenProject golden;
    AssetError error;
    Array<uint8> empty;
    REQUIRE(CreateLevel("Candidate", golden.Options, empty, error));
    ImportCandidate candidate;
    REQUIRE(PrepareImport(golden.Project.string(), golden.Source, ToSpan(empty), golden.Options, candidate, error));
    CHECK(candidate.HasPublishedCatalog);
    std::ofstream(golden.Project / "assets/catalog.json", std::ios::binary | std::ios::app) << " ";
    CHECK_FALSE(CommitImport(golden.Project.string(),
                             ToSpan(candidate.Level),
                             ToSpan(candidate.Catalog),
                             &candidate.PublishedCatalog,
                             golden.Source,
                             golden.Options,
                             error));
    CHECK(error.Code == AssetErrorCode::Conflict);
}

TEST_CASE("Invalid levels report the reference messages", "[scene_assets]")
{
    AssetError error;
    CHECK_FALSE(ValidateLevel(ToSpan(std::string_view("{}")), error));
    CHECK(error.Message.View() == "Invalid level fields");
    const std::string_view degenerate =
        R"({"camera":{"eye":[0,0,0],"fov":1.0,"target":[0,0,0],"up":[0,1,0]},)"
        R"("id":"00000000-0000-0000-0000-000000000001","imports":[],"name":"x","objects":[],)"
        R"("profile":"resident-reference-v1","version":1})";
    CHECK_FALSE(ValidateLevel(ToSpan(degenerate), error));
    CHECK(error.Message.View() == "Degenerate authored camera");
}

TEST_CASE("Level cameras accept valid physical settings and name an invalid one", "[scene_assets][physical]")
{
    const auto makeLevel = [](std::string_view physical) {
        return R"({"camera":{"eye":[0,0,3],"fov":1.0,"physical":)" + std::string(physical) +
               R"(,"target":[0,0,0],"up":[0,1,0]},)"
               R"("id":"00000000-0000-0000-0000-000000000001","imports":[],"name":"x","objects":[],)"
               R"("profile":"resident-reference-v1","version":1})";
    };
    AssetError error;
    CHECK(ValidateLevel(ToSpan(makeLevel("{}")), error));
    // The level's fov is the resolved copy of the focal length, not a second authored value.
    CHECK(ValidateLevel(ToSpan(makeLevel(R"({"lens":{"focal_length_mm":50}})")), error));
    CHECK_FALSE(ValidateLevel(ToSpan(makeLevel(R"({"lens":{"f_number":0}})")), error));
    CHECK(error.Message.View() == "Invalid camera.physical.lens.f_number: 0 is outside 0.1 to 1000");
    CHECK_FALSE(ValidateLevel(ToSpan(makeLevel("3")), error));
    CHECK(error.Message.View() == "Invalid camera.physical: must be an object");
}

TEST_CASE("Level hair-card slots cook into LUSCN v13 and reject unusable overrides", "[scene_assets][hair-card]")
{
    namespace format = ludus::content::scene_format;
    namespace resources = ludus::resources;
    GoldenProject golden;
    const std::string original = ToText(golden.Level);
    const std::string transform = R"("transform":[)";
    const auto withFirstObject = [&](std::string_view member) {
        std::string level = original;
        const usize at = level.find(transform);
        REQUIRE(at != std::string::npos);
        level.insert(at, std::string(member) + ",");
        return level;
    };
    const std::string hair = R"("hair_card":{"strand_direction_degrees":90,"primary_shift_degrees":-8,)"
                             R"("secondary_shift_degrees":12,"primary_weight":0.25,"secondary_weight":0.5})";
    AssetError error;
    Array<uint8> bundle;
    const std::string level = withFirstObject(hair);
    REQUIRE(ValidateLevel(ToSpan(level), error) == true);
    INFO(Describe(error));
    REQUIRE(AssembleLevel(golden.Project.string(), ToSpan(level), {}, bundle, error));
    uint32 version = 0;
    REQUIRE(
        ludus::foundation::core::TryReadLittleEndian<uint32>({bundle.GetData() + format::MAGIC.size(), sizeof(uint32)},
                                                             version) == true);
    CHECK(version == format::VERSION_13);
    resources::SceneDefinition scene;
    REQUIRE(resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), scene) == resources::Status::Ok);
    usize hairCards = 0;
    for (const resources::SceneMaterial& material : scene.Materials)
    {
        if (material.Scattering.Model != format::MaterialModel::HairCard)
        {
            continue;
        }
        ++hairCards;
        const format::HairCardParameters parameters = format::GetHairCardParameters(material.Scattering);
        CHECK(parameters.StrandDirectionDegrees == 90);
        CHECK(parameters.SecondaryShiftDegrees == 12);
        CHECK(parameters.SecondaryWeight == 0.5F);
        CHECK(material.Metallic == 0);
    }
    // Only the first slot became a card: its material record is split from the slots that inherit it.
    CHECK(hairCards == 1);

    // A cutoff needs a masked material, and a card cannot also hold a coating.
    const std::string unmasked = withFirstObject(hair.substr(0, hair.size() - 1) + R"(,"alpha_cutoff":0.5})");
    REQUIRE(ValidateLevel(ToSpan(unmasked), error) == true);
    CHECK_FALSE(AssembleLevel(golden.Project.string(), ToSpan(unmasked), {}, bundle, error));
    CHECK(std::string_view(error.Message.View()).find("mask cutoff needs a masked material") != std::string_view::npos);
    const std::string coated = withFirstObject(hair + R"(,"coating":{"alpha":0.5,"eta":1.5,"thickness":0.01})");
    CHECK_FALSE(ValidateLevel(ToSpan(coated), error));
    CHECK(std::string_view(error.Message.View()).find("cannot also hold a coating") != std::string_view::npos);
    const std::string outOfRange = withFirstObject(R"("hair_card":{"strand_direction_degrees":200,)"
                                                   R"("primary_shift_degrees":-8,"secondary_shift_degrees":12,)"
                                                   R"("primary_weight":0.25,"secondary_weight":0.5})");
    CHECK_FALSE(ValidateLevel(ToSpan(outOfRange), error));
    CHECK(std::string_view(error.Message.View()).find("strand direction in [-180, 180]") != std::string_view::npos);
}

TEST_CASE("Level skin slots cook into LUSCN v14 without metallic and reject unusable overrides", "[scene_assets][skin]")
{
    namespace format = ludus::content::scene_format;
    namespace resources = ludus::resources;
    GoldenProject golden;
    const std::string original = ToText(golden.Level);
    const std::string transform = R"("transform":[)";
    const auto withFirstObject = [&](std::string_view member) {
        std::string level = original;
        const usize at = level.find(transform);
        REQUIRE(at != std::string::npos);
        level.insert(at, std::string(member) + ",");
        return level;
    };
    const auto decode = [&](const std::string& level, resources::SceneDefinition& outScene) {
        AssetError error;
        Array<uint8> bundle;
        REQUIRE(ValidateLevel(ToSpan(level), error) == true);
        INFO(Describe(error));
        REQUIRE(AssembleLevel(golden.Project.string(), ToSpan(level), {}, bundle, error));
        uint32 version = 0;
        REQUIRE(ludus::foundation::core::TryReadLittleEndian<uint32>(
                    {bundle.GetData() + format::MAGIC.size(), sizeof(uint32)},
                    version) == true);
        CHECK(version == format::VERSION_14);
        REQUIRE(resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), outScene) ==
                resources::Status::Ok);
    };
    const std::string skin = R"("skin":{"scattering_distance":[0.004,0.0015,0.0007]})";
    resources::SceneDefinition scene;
    decode(withFirstObject(skin), scene);
    usize skinRecords = 0;
    for (const resources::SceneMaterial& material : scene.Materials)
    {
        if (material.Scattering.Model != format::MaterialModel::Skin)
        {
            continue;
        }
        ++skinRecords;
        CHECK(material.Scattering.K[0] == 0.004F);
        CHECK(material.Scattering.K[1] == 0.0015F);
        CHECK(material.Scattering.K[2] == 0.0007F);
        CHECK(material.Metallic == 0);
        CHECK(format::IsMaterialScatteringValid(material.Scattering) == true);
    }
    // Only the first slot became skin: its material record is split from the slots that inherit it.
    CHECK(skinRecords == 1);

    // An authored base colour and roughness replace the inherited ones; textures stay.
    const std::string surface = R"("skin":{"scattering_distance":[0.004,0.0015,0.0007],"base_color":[0.6,0.4,0.3],)"
                                R"("roughness":0.55})";
    decode(withFirstObject(surface), scene);
    skinRecords = 0;
    for (const resources::SceneMaterial& material : scene.Materials)
    {
        if (material.Scattering.Model != format::MaterialModel::Skin)
        {
            continue;
        }
        ++skinRecords;
        CHECK(material.HasSourceMaterial == true);
        CHECK(material.Reflectance == ludus::foundation::math::Vector3{0.6F, 0.4F, 0.3F});
        CHECK(material.Roughness == 0.55F);
        CHECK(material.Scattering.K[0] == 0.004F);
        CHECK(material.Metallic == 0);
    }
    CHECK(skinRecords == 1);

    // Every slot made skin, the golden area lights and the brass conductor included: the skin records drop the
    // conductor's metallic, which the decoder would reject, and the area lights keep emitting.
    std::string everySlot = original;
    for (usize at = everySlot.find(transform); at != std::string::npos;
         at = everySlot.find(transform, at + skin.size() + 1 + transform.size()))
    {
        everySlot.insert(at, skin + ",");
    }
    decode(everySlot, scene);
    usize emitters = 0;
    for (const resources::SceneMaterial& material : scene.Materials)
    {
        CHECK(material.Scattering.Model == format::MaterialModel::Skin);
        CHECK(material.Metallic == 0);
        emitters += material.Emission != ludus::foundation::math::Vector3{} ? 1 : 0;
    }
    CHECK(emitters > 0);

    // A skin slot holds exactly a scattering distance within [0, 0.1] m, and no other reflection override.
    AssetError error;
    const std::string coated = withFirstObject(skin + R"(,"coating":{"alpha":0.5,"eta":1.5,"thickness":0.01})");
    CHECK_FALSE(ValidateLevel(ToSpan(coated), error));
    CHECK(std::string_view(error.Message.View()).find("cannot also hold a coating") != std::string_view::npos);
    const std::string hair =
        withFirstObject(skin + R"(,"hair_card":{"strand_direction_degrees":90,"primary_shift_degrees":-8,)"
                               R"("secondary_shift_degrees":12,"primary_weight":0.25,"secondary_weight":0.5})");
    CHECK_FALSE(ValidateLevel(ToSpan(hair), error));
    CHECK(std::string_view(error.Message.View()).find("hair card") != std::string_view::npos);
    for (const std::string_view invalid : {R"("skin":{"scattering_distance":[0.2,0,0]})",
                                           R"("skin":{"scattering_distance":[-0.001,0,0]})",
                                           R"("skin":{"scattering_distance":[0.001,0.001]})",
                                           R"("skin":{})"})
    {
        CHECK_FALSE(ValidateLevel(ToSpan(withFirstObject(invalid)), error));
        CHECK(std::string_view(error.Message.View()).find("[0, 0.1] metres") != std::string_view::npos);
    }
    for (const std::string_view invalid : {R"("skin":{"scattering_distance":[0.001,0,0],"base_color":[1.5,0,0]})",
                                           R"("skin":{"scattering_distance":[0.001,0,0],"base_color":[0.5,0.5]})",
                                           R"("skin":{"scattering_distance":[0.001,0,0],"roughness":0.01})",
                                           R"("skin":{"scattering_distance":[0.001,0,0],"roughness":1.5})",
                                           R"("skin":{"scattering_distance":[0.001,0,0],"metallic":0})"})
    {
        CHECK_FALSE(ValidateLevel(ToSpan(withFirstObject(invalid)), error));
        CHECK(std::string_view(error.Message.View()).find("roughness in [0.045, 1]") != std::string_view::npos);
    }
}

TEST_CASE("Level created materials replace every slot of their imported material and reject unusable entries",
          "[scene_assets][material-repair]")
{
    namespace format = ludus::content::scene_format;
    namespace resources = ludus::resources;
    GoldenProject golden;
    const std::string original = ToText(golden.Level);
    const std::string materialMember = R"("material":")";
    const usize materialAt = original.find(materialMember);
    REQUIRE(materialAt != std::string::npos);
    const usize idAt = materialAt + materialMember.size();
    const std::string material = original.substr(idAt, original.find('"', idAt) - idAt);
    REQUIRE(material.starts_with("material/") == true);
    usize slots = 0;
    for (usize at = original.find(materialMember + material); at != std::string::npos;
         at = original.find(materialMember + material, at + 1))
    {
        ++slots;
    }
    REQUIRE(slots > 0);
    const auto withLevelMember = [&](std::string_view member) {
        std::string level = original;
        REQUIRE(level.starts_with('{') == true);
        level.insert(1, std::string(member) + ",");
        return level;
    };
    const auto withDefinition = [&](std::string_view definition) {
        return withLevelMember(R"("material_definitions":{")" + material + R"(":)" + std::string(definition) + "}");
    };
    const auto decode = [&](const std::string& level, resources::SceneDefinition& outScene) {
        AssetError error;
        Array<uint8> bundle;
        REQUIRE(ValidateLevel(ToSpan(level), error) == true);
        const bool isAssembled = AssembleLevel(golden.Project.string(), ToSpan(level), {}, bundle, error);
        INFO(Describe(error));
        REQUIRE(isAssembled == true);
        REQUIRE(resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), outScene) ==
                resources::Status::Ok);
    };
    resources::SceneDefinition unchanged;
    decode(original, unchanged);
    const usize materialCount = unchanged.Materials.GetSize();

    // A metallic-roughness definition replaces the material's model, base colour, metallic and roughness for every
    // slot that uses it, in one shared record.
    resources::SceneDefinition scene;
    decode(withDefinition(R"({"model":"metallic_roughness","base_color":[0.25,0.5,0.75],"metallic":0.3,)"
                          R"("roughness":0.6})"),
           scene);
    CHECK(scene.Materials.GetSize() == materialCount);
    const ludus::foundation::math::Vector3 created{0.25F, 0.5F, 0.75F};
    usize createdRecords = 0;
    for (const resources::SceneMaterial& record : scene.Materials)
    {
        if ((record.Reflectance == created) == false)
        {
            continue;
        }
        ++createdRecords;
        CHECK(record.HasSourceMaterial == true);
        CHECK(record.Scattering.Model == format::MaterialModel::MetallicRoughness);
        CHECK(record.Metallic == 0.3F);
        CHECK(record.Roughness == 0.6F);
        CHECK(format::IsMaterialScatteringValid(record.Scattering) == true);
    }
    CHECK(createdRecords == 1);

    // A diffuse definition holds only a base colour; the record has no metallic and full roughness.
    decode(withDefinition(R"({"model":"diffuse","base_color":[0.25,0.5,0.75]})"), scene);
    createdRecords = 0;
    for (const resources::SceneMaterial& record : scene.Materials)
    {
        if (record.Reflectance == created)
        {
            ++createdRecords;
            CHECK(record.Scattering.Model == format::MaterialModel::Diffuse);
            CHECK(record.Metallic == 0);
            CHECK(record.Roughness == 1);
        }
    }
    CHECK(createdRecords == 1);

    // A coated-diffuse definition is an ordered dielectric coat over a diffuse substrate: its base colour is the
    // substrate, and the coat controls seed the typed coat parameters a coating instance later overrides.
    decode(withDefinition(R"({"model":"coated_diffuse","base_color":[0.25,0.5,0.75],"coating_alpha":0.2,)"
                          R"("coating_eta":1.4,"coating_thickness":0.05})"),
           scene);
    createdRecords = 0;
    for (const resources::SceneMaterial& record : scene.Materials)
    {
        if (record.Reflectance == created)
        {
            ++createdRecords;
            CHECK(record.Scattering.Model == format::MaterialModel::CoatedDiffuse);
            CHECK(record.Scattering.AlphaU == 0.2F);
            CHECK(record.Scattering.AlphaV == 0.2F);
            CHECK(record.Scattering.CoatingEta == 1.4F);
            CHECK(record.Scattering.CoatingThickness == 0.05F);
            CHECK(format::IsMaterialScatteringValid(record.Scattering) == true);
            // The coat runs an internal walk, so a fixed-dimension profile cannot consume it.
            CHECK(format::SupportsFixedDimensionReflection(record.Scattering) == false);
        }
    }
    CHECK(createdRecords == 1);

    // A coated-conductor definition is metallic paint: the coat over a rough conductor. AlphaU is the coat's alpha
    // and AlphaV the conductor's; the record draws as a metal of the conductor's roughness in raster profiles.
    constexpr std::string_view COATED_CONDUCTOR =
        R"({"model":"coated_conductor","base_color":[0.25,0.5,0.75],"coating_alpha":0.05,"coating_eta":1.5,)"
        R"("coating_thickness":0.01,"conductor_alpha":0.09,"conductor_eta":[0.143,0.374,1.442],)"
        R"("conductor_k":[3.983,2.385,1.603]})";
    const auto checkPaint =
        [&](const resources::SceneDefinition& paint, float32 coatAlpha, float32 conductorAlpha, float32 redEta) {
            usize records = 0;
            for (const resources::SceneMaterial& record : paint.Materials)
            {
                if (record.Reflectance == created)
                {
                    ++records;
                    CHECK(record.Scattering.Model == format::MaterialModel::CoatedConductor);
                    CHECK(record.Scattering.AlphaU == coatAlpha);
                    CHECK(record.Scattering.AlphaV == conductorAlpha);
                    CHECK(record.Scattering.Eta[0] == redEta);
                    CHECK(record.Scattering.K[2] == 1.603F);
                    CHECK(record.Metallic == 1);
                    CHECK(math::Abs(record.Roughness - math::Sqrt(conductorAlpha)) < 1e-6F);
                    CHECK(format::IsMaterialScatteringValid(record.Scattering) == true);
                    CHECK(format::SupportsFixedDimensionReflection(record.Scattering) == false);
                }
            }
            CHECK(records == 1);
        };
    decode(withDefinition(COATED_CONDUCTOR), scene);
    checkPaint(scene, 0.05F, 0.09F, 0.143F);
    // A shared coating instance overrides both layers of every inheriting slot.
    const std::string paintWithShared =
        withLevelMember(R"("material_definitions":{")" + material + R"(":)" + std::string(COATED_CONDUCTOR) +
                        R"(},"shared_coatings":{")" + material +
                        R"(":{"alpha":0.2,"eta":1.4,"thickness":0,"conductor_alpha":0.25,)"
                        R"("conductor_eta":[0.2,0.374,1.442],"conductor_k":[3.983,2.385,1.603]}})");
    decode(paintWithShared, scene);
    checkPaint(scene, 0.2F, 0.25F, 0.2F);
    // A coat-only instance would drop the conductor, so assembly rejects it with the repair.
    {
        const std::string coatOnly =
            withLevelMember(R"("material_definitions":{")" + material + R"(":)" + std::string(COATED_CONDUCTOR) +
                            R"(},"shared_coatings":{")" + material + R"(":{"alpha":0.2,"eta":1.4,"thickness":0}})");
        AssetError rejection;
        Array<uint8> bundle;
        REQUIRE(ValidateLevel(ToSpan(coatOnly), rejection) == true);
        CHECK_FALSE(AssembleLevel(golden.Project.string(), ToSpan(coatOnly), {}, bundle, rejection));
        CHECK(std::string_view(rejection.Message.View()).find("needs its conductor alpha, IOR and extinction") !=
              std::string_view::npos);
    }

    // Entries need an imported material ID, a known model with exactly its members, and values in range.
    AssetError error;
    for (const std::string_view invalid :
         {R"({"model":"hair","base_color":[0.5,0.5,0.5]})",
          R"({"model":"diffuse","base_color":[0.5,0.5]})",
          R"({"model":"diffuse","base_color":[1.5,0.5,0.5]})",
          R"({"model":"diffuse","base_color":[0.5,0.5,0.5],"roughness":0.5})",
          R"({"model":"metallic_roughness","base_color":[0.5,0.5,0.5],"metallic":0.5})",
          R"({"model":"metallic_roughness","base_color":[0.5,0.5,0.5],"metallic":1.5,"roughness":0.5})",
          R"({"model":"metallic_roughness","base_color":[0.5,0.5,0.5],"metallic":0.5,"roughness":0.01})",
          R"({"model":"coated_diffuse","base_color":[0.5,0.5,0.5],"coating_eta":1.4,"coating_thickness":0.05})",
          R"({"model":"coated_diffuse","base_color":[0.5,0.5,0.5],"coating_alpha":0,"coating_eta":1.4,)"
          R"("coating_thickness":0.05})",
          R"({"model":"coated_diffuse","base_color":[0.5,0.5,0.5],"coating_alpha":0.2,"coating_eta":0.5,)"
          R"("coating_thickness":0.05})",
          R"({"model":"coated_diffuse","base_color":[0.5,0.5,0.5],"coating_alpha":0.2,"coating_eta":1.4,)"
          R"("coating_thickness":-0.1})",
          R"({"model":"coated_conductor","base_color":[0.5,0.5,0.5],"coating_alpha":0.05,"coating_eta":1.5,)"
          R"("coating_thickness":0.01})",
          R"({"model":"coated_conductor","base_color":[0.5,0.5,0.5],"coating_alpha":0.05,"coating_eta":1.5,)"
          R"("coating_thickness":0.01,"conductor_alpha":0,"conductor_eta":[1,1,1],"conductor_k":[2,2,2]})",
          R"({"model":"coated_conductor","base_color":[0.5,0.5,0.5],"coating_alpha":0.05,"coating_eta":1.5,)"
          R"("coating_thickness":0.01,"conductor_alpha":0.1,"conductor_eta":[0,1,1],"conductor_k":[2,2,2]})",
          R"({"model":"coated_conductor","base_color":[0.5,0.5,0.5],"coating_alpha":0.05,"coating_eta":1.5,)"
          R"("coating_thickness":0.01,"conductor_alpha":0.1,"conductor_eta":[1,1,1],"conductor_k":[2,-2,2]})"})
    {
        INFO(invalid);
        CHECK_FALSE(ValidateLevel(ToSpan(withDefinition(invalid)), error));
        CHECK(std::string_view(error.Message.View()).find("Create it again from the import") != std::string_view::npos);
    }
    CHECK_FALSE(ValidateLevel(
        ToSpan(withLevelMember(R"("material_definitions":{"mesh/x":{"model":"diffuse","base_color":[0,0,0]}})")),
        error));
    CHECK_FALSE(ValidateLevel(ToSpan(withLevelMember(R"("material_definitions":[])")), error));
    CHECK(error.Message.View() == "Invalid created material table");
    // A material is either mapped or replaced by a created material, not both.
    const std::string both = withLevelMember(R"("material_definitions":{")" + material +
                                             R"(":{"model":"diffuse","base_color":[0,0,0]}},"material_mappings":{")" +
                                             material + R"(":"material/00000000-0000-0000-0000-000000000009"})");
    CHECK_FALSE(ValidateLevel(ToSpan(both), error));
    CHECK(std::string_view(error.Message.View()).find("Keep one repair") != std::string_view::npos);
}

TEST_CASE("Composed level transforms match the assembled bundle bit for bit", "[scene_assets]")
{
    namespace format = ludus::content::scene_format;
    namespace resources = ludus::resources;
    GoldenProject golden;
    std::string level = ToText(golden.Level);
    // Give the first object a rotated, scaled placement with integer and fractional numbers, and
    // parent the second object to it, so the parent chain composes in float64 before narrowing.
    const std::string identity = R"("transform":[1.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0])";
    const usize first = level.find(identity);
    REQUIRE(first != std::string::npos);
    level.replace(first, identity.size(), R"("transform":[0.0,0.7,0.1,-0.3,0.0,0.2,0,0,1.3,10.25,-0.1,3])");
    const usize second = level.find(identity);
    REQUIRE(second != std::string::npos);
    level.replace(second, identity.size(), R"("transform":[1.1,0.2,0.0,0.0,0.9,0.3,0.0,0.0,1,0.37,1.0,-2.5])");
    const std::string orphan = R"("parent":"")";
    const usize secondParent = level.rfind(orphan, second);
    REQUIRE(secondParent != std::string::npos);
    REQUIRE(secondParent > first);
    level.replace(secondParent, orphan.size(), R"("parent":"00000000-0000-0000-0000-000000000003")");

    AssetError error;
    Array<uint8> bundle;
    INFO(Describe(error));
    REQUIRE(AssembleLevel(golden.Project.string(), ToSpan(level), {}, bundle, error));
    resources::SceneDefinition scene;
    REQUIRE(resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), scene) == resources::Status::Ok);
    Array<float32> transforms;
    REQUIRE(ComposeLevelTransforms(ToSpan(level), transforms, error));
    REQUIRE(transforms.GetSize() == scene.Objects.GetSize() * format::OBJECT_TRANSFORM_COMPONENTS);
    for (usize i = 0; i < scene.Objects.GetSize(); ++i)
    {
        INFO(i);
        const math::Affine3& meshToWorld = scene.Objects[i].Transform;
        const float32* composed = transforms.GetData() + i * format::OBJECT_TRANSFORM_COMPONENTS;
        for (usize column = 0; column < 3; ++column)
        {
            CHECK(std::bit_cast<uint32>(meshToWorld.Columns[column].X) == std::bit_cast<uint32>(composed[column * 3]));
            CHECK(std::bit_cast<uint32>(meshToWorld.Columns[column].Y) ==
                  std::bit_cast<uint32>(composed[column * 3 + 1]));
            CHECK(std::bit_cast<uint32>(meshToWorld.Columns[column].Z) ==
                  std::bit_cast<uint32>(composed[column * 3 + 2]));
        }
        CHECK(std::bit_cast<uint32>(meshToWorld.Translation.X) == std::bit_cast<uint32>(composed[9]));
        CHECK(std::bit_cast<uint32>(meshToWorld.Translation.Y) == std::bit_cast<uint32>(composed[10]));
        CHECK(std::bit_cast<uint32>(meshToWorld.Translation.Z) == std::bit_cast<uint32>(composed[11]));
    }
    // The child's world translation includes its parent's: the composition is not a copy of the level.
    CHECK(transforms[format::OBJECT_TRANSFORM_COMPONENTS + 9] != 0.37F);

    // Each authored number is in range, but a chain of 1e12 scales carries the last object beyond float32.
    std::string unbounded = R"({"camera":{"eye":[0,0,3],"fov":1.0,"target":[0,0,0],"up":[0,1,0]},)"
                            R"("id":"00000000-0000-0000-0000-000000000001","imports":[],"name":"Chain","objects":[)";
    constexpr usize CHAIN_LENGTH = 4;
    for (usize i = 0; i < CHAIN_LENGTH; ++i)
    {
        const std::string parent = i == 0 ? std::string() : "00000000-0000-0000-0000-00000000001" + std::to_string(i);
        unbounded += std::string(i == 0 ? "" : ",") + R"({"id":"00000000-0000-0000-0000-00000000001)" +
                     std::to_string(i + 1) + R"(","material":"material/0541101d-6fe8-5e87-b056-6d9be61a5213",)" +
                     R"("mesh":"mesh/312d1234-1ad2-5894-9ef8-dc2bfad15547","name":"Link","parent":")" + parent +
                     R"(","transform":[1e12,0,0,0,1e12,0,0,0,1e12,0,0,0]})";
    }
    unbounded += R"(],"profile":"resident-reference-v1","version":1})";
    REQUIRE(ValidateLevel(ToSpan(unbounded), error));
    const usize before = transforms.GetSize();
    CHECK_FALSE(ComposeLevelTransforms(ToSpan(unbounded), transforms, error));
    CHECK(error.Message.View() == "World transform outside float32 range");
    CHECK(transforms.GetSize() == before);
    CHECK_FALSE(ComposeLevelTransforms(ToSpan(std::string_view("{}")), transforms, error));
    CHECK(transforms.GetSize() == before);
}

namespace
{
/// The `level` member of an Editor response, as canonical bytes.
std::string GetResponseMember(const Array<uint8>& response, std::string_view member)
{
    detail::JsonTree tree;
    detail::JsonIndex root = detail::NO_JSON_NODE;
    content::MessageText message;
    REQUIRE(detail::ParsePythonJson(ToSpan(response), tree, root, message));
    const detail::JsonIndex value = tree.GetMember(root, member);
    REQUIRE(value != detail::NO_JSON_NODE);
    if (tree.GetKind(value) == detail::JsonKind::String)
    {
        return std::string(tree.GetText(value));
    }
    Array<uint8> bytes;
    REQUIRE(detail::WriteCanonicalJson(tree, value, bytes));
    return ToText(bytes);
}

/// Compare one Editor response and its scene with the scene_editor.py capture.
void CheckEditorStep(const EditorSceneResult& result, const std::string& step)
{
    INFO(step);
    const std::filesystem::path editor = std::filesystem::path(GOLDENS) / "expected/files/editor";
    CHECK(ToText(result.Response) == ReadWhole(editor / (step + ".json")) + "\n");
    const std::string scenes = ReadWhole(editor / "scenes.json");
    const usize at = scenes.find("\"" + step + "\"");
    if (at == std::string::npos)
    {
        CHECK(result.Scene.GetSize() == 0);
        return;
    }
    CHECK(scenes.find(HexOf(ToText(result.Scene)), at) == scenes.find("\"sha256\": \"", at) + 11);
}
} // namespace

TEST_CASE("Editor Save checks the original source before replacing a changed level", "[scene_assets][publication]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    const std::string saved = ToText(golden.Saved);
    const std::string expected = HexOf(saved);
    const std::string catalog = ReadWhole(golden.Project / "assets/catalog.json");
    std::string draft = saved;
    constexpr std::string_view NAME = "Golden";
    const usize name = draft.find(NAME);
    REQUIRE(name != std::string::npos);
    draft.replace(name, NAME.size(), "Changed");

    EditorSceneRequest request;
    request.Operation = EditorSceneOperation::Save;
    request.Root = root;
    request.Path = "scenes/main.lulevel";
    request.Level = ToSpan(draft);
    request.HasExpected = true;
    request.Expected = expected;
    request.ShouldVerifySourceInputs = true;
    EditorSceneResult result;
    AssetError error;
    REQUIRE_FALSE(OperateEditorScene(request, golden.Options, result, error));
    CHECK(error.Code == AssetErrorCode::Conflict);
    CHECK(error.Message.View().find(VIRTUAL_ORIGIN) != std::string_view::npos);
    CHECK(HexOf(ReadWhole(golden.Project / request.Path)) == expected);
    CHECK(ReadWhole(golden.Project / "assets/catalog.json") == catalog);

    request.ShouldVerifySourceInputs = false;
    REQUIRE(OperateEditorScene(request, golden.Options, result, error));
    CHECK(ReadWhole(golden.Project / request.Path) == draft);
}

namespace
{
struct PublicationProbe final
{
    std::filesystem::path Destination;
    std::filesystem::path Held;
    bool ShouldHide = false;
    bool IsCancelled = false;
    usize Publications = 0;
    std::error_code MoveError;

    static void Report(void* context, std::string_view stage) noexcept
    {
        PublicationProbe& probe = *static_cast<PublicationProbe*>(context);
        if (stage == "published")
        {
            ++probe.Publications;
            probe.IsCancelled = true;
            if (probe.ShouldHide == true)
            {
                std::filesystem::rename(probe.Destination, probe.Held, probe.MoveError);
            }
        }
    }

    static bool IsRequested(void* context) noexcept
    {
        return static_cast<PublicationProbe*>(context)->IsCancelled;
    }
};
} // namespace

TEST_CASE("Editor publication receipts distinguish a rejection from a lost readback", "[scene_assets][publication]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    const std::string original = ToText(golden.Saved);
    const std::string previous = HexOf(original);
    const std::filesystem::path level = golden.Project / "scenes/main.lulevel";
    const std::filesystem::path catalog = golden.Project / "assets/catalog.json";
    const std::string oldCatalog = ReadWhole(catalog);
    const std::string baseline = HexOf(oldCatalog);
    AssetError error;
    Array<uint8> empty;
    REQUIRE(CreateLevel("Changed", golden.Options, empty, error));
    ImportCandidate prepared;
    // A distinct source identity makes the second catalog different from the first.
    golden.Options.SourceOrigin = "/ludus-golden/second";
    REQUIRE(PrepareImport(root, golden.Source, ToSpan(empty), golden.Options, prepared, error));
    REQUIRE(ToText(prepared.Catalog) != oldCatalog);

    PublicationProbe probe;
    SECTION("Late cancellation cannot reject an installed revision")
    {
        probe.ShouldHide = false;
    }
    SECTION("A failed readback preserves the receipt for reconciliation")
    {
        probe.ShouldHide = true;
    }
    probe.Held = golden.Work / "temporarily-hidden";
    EditorSceneProgress progress{&PublicationProbe::Report, &probe};
    Cancellation cancellation{&PublicationProbe::IsRequested, &probe};
    golden.Options.CancelOrNull = &cancellation;
    EditorSceneRequest request;
    request.Root = root;
    request.HasExpected = true;
    request.ProgressOrNull = &progress;
    EditorSceneReceipt receipt;
    EditorSceneResult result;
    const auto exercise = [&](const std::string& before, const Array<uint8>& proposed) {
        probe.IsCancelled = true;
        probe.Publications = 0;
        REQUIRE_FALSE(OperateEditorScene(request, golden.Options, result, error, &receipt));
        CHECK(error.Code == AssetErrorCode::InstallCancelled);
        CHECK(receipt.Publication == EditorScenePublication::None);
        CHECK(ReadWhole(probe.Destination) == before);
        CHECK(probe.Publications == 0);

        probe.IsCancelled = false;
        if (probe.ShouldHide == false)
        {
            REQUIRE(OperateEditorScene(request, golden.Options, result, error, &receipt));
            CHECK(probe.IsCancelled == true);
            CHECK(probe.Publications == 1);
            CHECK(receipt.Publication == EditorScenePublication::Verified);
            CHECK(receipt.Revision == content::Hash(ToSpan(proposed)));
            CHECK(ReadWhole(probe.Destination) == ToText(proposed));
            return;
        }
        const std::string lastResponse = ToText(result.Response);
        REQUIRE_FALSE(OperateEditorScene(request, golden.Options, result, error, &receipt));
        INFO(Describe(error));
        REQUIRE(probe.Publications == 1);
        REQUIRE_FALSE(probe.MoveError);
        REQUIRE(receipt.Publication == EditorScenePublication::Unverified);
        CHECK(error.Code == AssetErrorCode::RecoveryRequired);
        CHECK(error.Message.View().find(probe.Destination.filename().string()) != std::string_view::npos);
        CHECK(ToText(result.Response) == lastResponse);
        CHECK(receipt.Revision == content::Hash(ToSpan(proposed)));
        CHECK(ReadWhole(probe.Held) == ToText(proposed));

        // An external writer intervenes. Reconciliation must neither adopt nor replace its bytes.
        const std::string destination = probe.Destination.string();
        REQUIRE(WriteFileAtomically(destination, ToSpan(before), error));
        CHECK_FALSE(VerifyEditorScenePublication(request, receipt, error));
        CHECK(error.Message.View().find("changed") != std::string_view::npos);
        CHECK(ReadWhole(probe.Destination) == before);
        // Restore access to the original publication and retry the read only, even with a late cancel.
        REQUIRE(std::filesystem::remove(probe.Destination));
        std::filesystem::rename(probe.Held, probe.Destination);
        REQUIRE(VerifyEditorScenePublication(request, receipt, error));
        CHECK(receipt.Publication == EditorScenePublication::Verified);
        CHECK(probe.Publications == 1);
        CHECK(ReadWhole(probe.Destination) == ToText(proposed));
    };

    request.Operation = EditorSceneOperation::CommitImport;
    request.Source = golden.Source;
    request.Catalog = ToSpan(prepared.Catalog);
    request.Level = ToSpan(prepared.Level);
    request.Expected = baseline;
    probe.Destination = catalog;
    exercise(oldCatalog, prepared.Catalog);
    CHECK(ReadWhole(level) == original);

    request.Operation = EditorSceneOperation::Save;
    request.Catalog = {};
    request.Path = "scenes/main.lulevel";
    request.Expected = previous;
    probe.Destination = level;
    exercise(original, prepared.Level);

    EditorSceneRequest reopen;
    reopen.Root = root;
    reopen.Operation = EditorSceneOperation::Open;
    reopen.Path = request.Path;
    REQUIRE(OperateEditorScene(reopen, {}, result, error));
    CHECK(GetResponseMember(result.Response, "disk") == HexOf(ToText(prepared.Level)));
    CHECK(GetResponseMember(result.Response, "level") == ToText(prepared.Level));
    CHECK(ReadWhole(catalog) == ToText(prepared.Catalog));
}

TEST_CASE("In-process Editor operations match scene_editor.py responses", "[scene_assets][goldens]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    std::filesystem::create_directories(project);
    const std::string root = project.string();
    const std::string source = std::string(GOLDENS) + "/source";
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.ShouldPreserveReferenceMaterials = false;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Golden", options, level, error));

    usize stages = 0;
    EditorSceneProgress progress{[](void* context, std::string_view) noexcept { ++*static_cast<usize*>(context); },
                                 &stages};
    EditorSceneRequest request;
    request.Root = root;
    request.Source = source;
    request.ProgressOrNull = &progress;

    request.Operation = EditorSceneOperation::Import;
    request.Level = ToSpan(level);
    EditorSceneResult imported;
    INFO(Describe(error));
    REQUIRE(OperateEditorScene(request, options, imported, error));
    CheckEditorStep(imported, "1-import");
    CHECK(ToText(imported.Catalog) ==
          ReadWhole(std::filesystem::path(GOLDENS) / "expected/files/editor/1-import.catalog.json"));
    CHECK(stages > 0);
    CHECK(std::filesystem::exists(project / "assets/catalog.json") == false);

    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    request.HasExpected = false;
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, options, committed, error));
    CheckEditorStep(committed, "2-commit");

    request.Operation = EditorSceneOperation::Save;
    request.Path = "scenes/main.lulevel";
    request.Catalog = {};
    EditorSceneResult saved;
    REQUIRE(OperateEditorScene(request, options, saved, error));
    CheckEditorStep(saved, "3-save");

    request.Operation = EditorSceneOperation::Open;
    request.Level = {};
    EditorSceneResult opened;
    REQUIRE(OperateEditorScene(request, options, opened, error));
    CheckEditorStep(opened, "4-open");

    std::string renamed = GetResponseMember(opened.Response, "level");
    const usize name = renamed.find("\"name\":", renamed.find("\"objects\":"));
    REQUIRE(name != std::string::npos);
    renamed.replace(name + 8, renamed.find('"', name + 8) - (name + 8), "Renamed");
    request.Operation = EditorSceneOperation::Assemble;
    request.Level = ToSpan(renamed);
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, options, assembled, error));
    CheckEditorStep(assembled, "5-assemble");

    const std::string disk = GetResponseMember(opened.Response, "disk");
    request.Operation = EditorSceneOperation::Save;
    request.HasExpected = true;
    request.Expected = disk;
    EditorSceneResult resaved;
    REQUIRE(OperateEditorScene(request, options, resaved, error));
    CheckEditorStep(resaved, "6-save");

    // The bytes on disk changed: the stale digest now conflicts.
    REQUIRE_FALSE(OperateEditorScene(request, options, resaved, error));
    CHECK(error.Code == AssetErrorCode::Conflict);

    bool isCancelled = true;
    Cancellation cancel{[](void* context) noexcept { return *static_cast<bool*>(context); }, &isCancelled};
    AssetOptions cancelling = options;
    cancelling.CancelOrNull = &cancel;
    request.Operation = EditorSceneOperation::Import;
    request.Level = ToSpan(renamed);
    request.HasExpected = false;
    REQUIRE_FALSE(OperateEditorScene(request, cancelling, imported, error));
    CHECK(error.Code == AssetErrorCode::InstallCancelled);

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

namespace
{
/// Write a small general pbrt-v4 scene (outside the reference profile) to directory/name.
void WriteBestEffortSource(const std::filesystem::path& directory, std::string_view name)
{
    std::filesystem::create_directories(directory);
    std::ofstream(directory / std::string(name), std::ios::binary)
        << "LookAt 0 1 4  0 0 0  0 1 0\nCamera \"perspective\" \"float fov\" [ 45 ]\n"
           "Film \"rgb\" \"integer xresolution\" [ 64 ] \"integer yresolution\" [ 64 ]\n"
           "Sampler \"halton\"\nWorldBegin\n"
           "LightSource \"infinite\" \"rgb L\" [ .2 .2 .2 ]\n"
           "Material \"diffuse\" \"rgb reflectance\" [ .6 .5 .4 ]\n"
           "Shape \"trianglemesh\" \"point3 P\" [ -1 0 -1  1 0 -1  1 0 1  -1 0 1 ]\n"
           "  \"integer indices\" [ 0 1 2  0 2 3 ]\n"
           "AttributeBegin\nAreaLightSource \"diffuse\" \"rgb L\" [ 4 4 4 ]\n"
           "Shape \"sphere\" \"float radius\" [ .25 ]\nAttributeEnd\n";
    std::ofstream(directory / "LICENSE.txt", std::ios::binary) << "CC0 synthetic best-effort fixture\n";
}
} // namespace

TEST_CASE("Editor import routes general pbrt files to pbrt-best-effort-v1", "[scene_assets]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    WriteBestEffortSource(source, "room.pbrt");
    const std::string root = project.string();
    const std::string sourceText = source.string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = "room.pbrt";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Best effort", options, level, error));
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);

    // The dry-run preview writes nothing and describes the planned cook.
    request.Operation = EditorSceneOperation::PreviewImport;
    EditorSceneResult preview;
    INFO(Describe(error));
    REQUIRE(OperateEditorScene(request, options, preview, error));
    const std::string previewText = ToText(preview.Response);
    CHECK(GetResponseMember(preview.Response, "profile") == "pbrt-best-effort-v1");
    CHECK(previewText.find("\"dry_run\":true") != std::string::npos);
    CHECK(previewText.find("ENVIRONMENT_FALLBACK") != std::string::npos);
    CHECK(preview.Scene.IsEmpty() == true);
    CHECK(std::filesystem::exists(project / "assets") == false);

    // Import, commit and reassemble: the stored report comes back with the level.
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    const bool isImported = OperateEditorScene(request, options, imported, error);
    INFO(Describe(error));
    REQUIRE(isImported);
    CHECK(imported.Scene.IsEmpty() == false);
    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, options, committed, error));
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, options, assembled, error));
    const std::string reports = GetResponseMember(assembled.Response, "import_reports");
    CHECK(reports.find("\"importer\":\"pbrt-best-effort-v1\"") != std::string::npos);
    CHECK(reports.find("\"dry_run\":false") != std::string::npos);
    CHECK(GetResponseMember(assembled.Response, "warnings").find("ENVIRONMENT_FALLBACK") != std::string::npos);

    // A changed source input is detected before publication.
    std::ofstream(source / "room.pbrt", std::ios::app) << "# edited\n";
    request.Operation = EditorSceneOperation::CommitImport;
    request.Catalog = ToSpan(imported.Catalog);
    EditorSceneResult stale;
    CHECK(OperateEditorScene(request, options, stale, error) == false);

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("Editor import routes glTF, GLB and OBJ entries to their best-effort profiles", "[scene_assets]")
{
    struct Fixture
    {
        std::string_view Directory;
        std::string_view Entry;
        std::string_view Profile;
        usize MaskedMaterials = 0;
        usize SurfaceMaps = 0;
        usize EmissionMaps = 0;
    };
    const Fixture fixtures[] = {
        {"gltf/instanced", "scene.gltf", "gltf-best-effort-v1", 0, 1},
        {"gltf/embedded", "scene.glb", "gltf-best-effort-v1", 0, 1},
        {"gltf/maps", "scene.gltf", "gltf-best-effort-v1", 0, 1, 1},
        {"obj/room", "room.obj", "obj-best-effort-v1", 0, 1},
        {"obj/cutout", "cutout.obj", "obj-best-effort-v1", 2},
    };
    for (const Fixture& fixture : fixtures)
    {
        INFO(fixture.Entry);
        const std::filesystem::path work = MakeWorkDirectory();
        const std::filesystem::path project = work / "project";
        const std::filesystem::path source = work / "source";
        std::filesystem::create_directories(project);
        std::filesystem::copy(std::filesystem::path(LUDUS_SCENE_IMPORT_FIXTURES_DIR) / std::string(fixture.Directory),
                              source,
                              std::filesystem::copy_options::recursive);
        const std::string root = project.string();
        const std::string sourceText = source.string();
        SequentialUuids counter;
        UuidSource uuids{&SequentialUuids::Generate, &counter};
        AssetOptions options;
        options.UuidsOrNull = &uuids;
        options.SourceOrigin = VIRTUAL_ORIGIN;
        options.SourceEntry = fixture.Entry;
        AssetError error;
        Array<uint8> level;
        REQUIRE(CreateLevel("Imported", options, level, error));
        EditorSceneRequest request;
        request.Root = root;
        request.Source = sourceText;
        request.Level = ToSpan(level);
        request.Operation = EditorSceneOperation::PreviewImport;
        EditorSceneResult preview;
        const bool isPreviewed = OperateEditorScene(request, options, preview, error);
        INFO(Describe(error));
        REQUIRE(isPreviewed);
        CHECK(GetResponseMember(preview.Response, "profile") == fixture.Profile);

        request.Operation = EditorSceneOperation::Import;
        EditorSceneResult imported;
        const bool isImported = OperateEditorScene(request, options, imported, error);
        INFO(Describe(error));
        REQUIRE(isImported);
        // The assembled scene is what the editor viewport installs.
        CHECK(imported.Scene.IsEmpty() == false);
        const std::string candidate = GetResponseMember(imported.Response, "level");
        // Objects take their source material's name rather than a number.
        CHECK(candidate.find("Imported object") == std::string::npos);
        if (fixture.Entry == "room.obj")
        {
            CHECK(candidate.find("\"name\":\"Checker\"") != std::string::npos);
            CHECK(candidate.find("\"name\":\"BoxPbr\"") != std::string::npos);
        }
        request.Operation = EditorSceneOperation::CommitImport;
        request.Level = ToSpan(candidate);
        request.Catalog = ToSpan(imported.Catalog);
        EditorSceneResult committed;
        REQUIRE(OperateEditorScene(request, options, committed, error));
        request.Operation = EditorSceneOperation::Assemble;
        request.Catalog = {};
        EditorSceneResult assembled;
        REQUIRE(OperateEditorScene(request, options, assembled, error));
        REQUIRE(assembled.Scene.IsEmpty() == false);
        // Best-effort imports are LUSCN v7: indexed tangent-framed meshes with implicit bake
        // charts, and material alpha masks and maps that survive the catalog's descriptions.
        uint32 version = 0;
        REQUIRE(assembled.Scene.GetSize() > ludus::content::scene_format::MAGIC.size() + sizeof(uint32));
        REQUIRE(core::TryReadLittleEndian<uint32>(
                    {assembled.Scene.GetData() + ludus::content::scene_format::MAGIC.size(), sizeof(uint32)},
                    version) == true);
        CHECK(version == ludus::content::scene_format::VERSION_7);
        ludus::resources::SceneDefinition decoded;
        REQUIRE(ludus::resources::SceneDefinition::Decode(assembled.Scene.GetData(),
                                                          assembled.Scene.GetSize(),
                                                          decoded) == ludus::resources::Status::Ok);
        usize maskedCount = 0;
        usize surfaceCount = 0;
        usize emissionCount = 0;
        for (const ludus::resources::SceneMaterial& material : decoded.Materials)
        {
            maskedCount += material.IsAlphaMasked == true ? 1 : 0;
            if (material.SurfaceTexture != ludus::content::scene_format::NO_TEXTURE)
            {
                ++surfaceCount;
                CHECK(decoded.Textures[material.SurfaceTexture].IsLinear == true);
            }
            emissionCount += material.EmissionTexture != ludus::content::scene_format::NO_TEXTURE ? 1 : 0;
        }
        CHECK(maskedCount == fixture.MaskedMaterials);
        CHECK(surfaceCount == fixture.SurfaceMaps);
        CHECK(emissionCount == fixture.EmissionMaps);
        bool hasTangent = false;
        for (const ludus::resources::SceneMesh& mesh : decoded.Meshes)
        {
            REQUIRE(mesh.Tangents.GetSize() == mesh.Positions.GetSize());
            for (const ludus::foundation::math::Vector4& tangent : mesh.Tangents)
            {
                hasTangent = hasTangent == true || tangent.W != 0;
            }
        }
        CHECK(hasTangent == (fixture.SurfaceMaps != 0));
        bool hasSharedVertices = false;
        for (const ludus::resources::SceneMesh& mesh : decoded.Meshes)
        {
            CHECK(mesh.BakeTexcoords.IsEmpty() == true);
            hasSharedVertices = hasSharedVertices == true || mesh.Positions.GetSize() < mesh.Indices.GetSize();
        }
        CHECK(hasSharedVertices == true);
        const std::string reports = GetResponseMember(assembled.Response, "import_reports");
        CHECK(reports.find("\"importer\":\"" + std::string(fixture.Profile) + "\"") != std::string::npos);

        std::error_code ignored;
        std::filesystem::remove_all(work, ignored);
    }
}

TEST_CASE("Editor import keeps the creator credit a glTF embeds", "[scene_assets]")
{
    constexpr std::string_view VERSION_MEMBER = "\"version\"";
    constexpr std::string_view CREDIT = "2026 Ada Example, CC BY 4.0";
    constexpr std::string_view LICENSE_TEXT = "Fixture licence\n";
    const std::string missing = "No LICENSE.txt or LICENSE.md was found beside the imported scene.\n";
    const std::string embedded = "Credit embedded in the imported scene: " + std::string(CREDIT) + "\n" + missing;
    struct Source
    {
        /// JSON value of `asset.copyright`; empty omits the member.
        std::string Copyright;
        std::string_view License;
        std::string_view Author;
        std::string Record;
    };
    const Source sources[] = {
        {"", "", "See retained LICENSE.txt", missing},
        {"\"" + std::string(CREDIT) + "\"", "", CREDIT, embedded},
        // The author's own licence file stays verbatim.
        {"\"" + std::string(CREDIT) + "\"", LICENSE_TEXT, CREDIT, std::string(LICENSE_TEXT)},
        // The specification asks for a string. Any other value is ignored rather than rejecting the model.
        {"2026", "", "See retained LICENSE.txt", missing},
    };
    for (const Source& expected : sources)
    {
        CAPTURE(expected.Copyright, expected.License);
        const std::filesystem::path work = MakeWorkDirectory();
        const std::filesystem::path project = work / "project";
        const std::filesystem::path source = work / "source";
        std::filesystem::create_directories(project);
        std::filesystem::copy(std::filesystem::path(LUDUS_SCENE_IMPORT_FIXTURES_DIR) / "gltf/instanced",
                              source,
                              std::filesystem::copy_options::recursive);
        std::string text = ReadWhole(source / "scene.gltf");
        const usize version = text.find(VERSION_MEMBER);
        REQUIRE(version != std::string::npos);
        if (expected.Copyright.empty() == false)
        {
            text.insert(version, "\"copyright\": " + expected.Copyright + ", ");
        }
        std::ofstream(source / "scene.gltf", std::ios::binary) << text;
        std::filesystem::remove(source / "LICENSE.txt");
        if (expected.License.empty() == false)
        {
            std::ofstream(source / "LICENSE.txt", std::ios::binary) << expected.License;
        }
        const std::string root = project.string();
        const std::string sourceText = source.string();
        SequentialUuids counter;
        UuidSource uuids{&SequentialUuids::Generate, &counter};
        AssetOptions options;
        options.UuidsOrNull = &uuids;
        options.SourceOrigin = VIRTUAL_ORIGIN;
        options.SourceEntry = "scene.gltf";
        AssetError error;
        Array<uint8> level;
        REQUIRE(CreateLevel("Imported", options, level, error) == true);
        EditorSceneRequest request;
        request.Root = root;
        request.Source = sourceText;
        request.Level = ToSpan(level);
        request.Operation = EditorSceneOperation::Import;
        EditorSceneResult imported;
        const bool isImported = OperateEditorScene(request, options, imported, error);
        INFO(Describe(error));
        REQUIRE(isImported == true);

        // Read what a packaged World's asset closure would carry: the licence record and the scene manifest.
        const std::string author = "\"author\":\"" + std::string(expected.Author) + "\"";
        usize recordCount = 0;
        usize manifestCount = 0;
        // The import cache keeps its own copy of both; it is never packaged.
        const std::map<std::string, std::string> files = ReadTree(project, true);
        for (const std::pair<const std::string, std::string>& file : files)
        {
            recordCount += file.second == expected.Record ? 1 : 0;
            manifestCount += file.second.find(author) != std::string::npos ? 1 : 0;
        }
        CHECK(recordCount == 1);
        CHECK(manifestCount == 1);

        std::error_code ignored;
        std::filesystem::remove_all(work, ignored);
    }
}

TEST_CASE("Editor import explains the glTF skinning fallback and retains static placement", "[scene_assets]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::string root = work.string();
    const std::string source = (std::filesystem::path(LUDUS_SCENE_IMPORT_FIXTURES_DIR) / "gltf/skinned").string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = "scene.gltf";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Skinned glTF", options, level, error) == true);

    EditorSceneRequest request;
    request.Root = root;
    request.Source = source;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::PreviewImport;
    EditorSceneResult preview;
    REQUIRE(OperateEditorScene(request, options, preview, error) == true);
    const std::string previewText = ToText(preview.Response);
    CHECK(previewText.find("\"code\":\"ANIMATION_IGNORED\"") != std::string::npos);
    CHECK(previewText.find("\"severity\":\"warning\"") != std::string::npos);
    CHECK(previewText.find("places the undeformed mesh using the node transform") != std::string::npos);
    CHECK(previewText.find("Bake the desired pose to a static mesh and re-export") != std::string::npos);
    CHECK(previewText.find("bind pose") == std::string::npos);

    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    REQUIRE(OperateEditorScene(request, options, imported, error) == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(imported.Scene.GetData(), imported.Scene.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Objects.GetSize() == 1);
    const ludus::resources::SceneObject& object = decoded.Objects[0];
    const ludus::resources::SceneMesh& mesh = decoded.Meshes[object.Mesh];
    REQUIRE(mesh.Positions.GetSize() == 3);
    CHECK(math::TransformPoint(object.Transform, mesh.Positions[0]) == math::Vector3{1, 0, 0});

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("Editor import keeps closure programs through the catalog and assembly", "[scene_assets][program]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::create_directories(source);
    {
        std::ofstream file(source / "room.luscene.json", std::ios::binary);
        file << R"({"format": "ludus.scene", "version": 1, "name": "Program room",
            "materials": [{"name": "Rust", "model": "program", "base_color": [0.6, 0.3, 0.1],
              "program": {"version": 1, "lobes": [{"operation": "diffuse", "weight": 1}]}}],
            "objects": [{"name": "Block", "material": "Rust", "positions": [[0, 0, 0], [1, 0, 0], [0, 1, 0]],
                         "polygons": [[0, 1, 2]]}]})";
    }
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = "room.luscene.json";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Imported", options, level, error));
    const std::string root = project.string();
    const std::string sourceText = source.string();
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    const bool isImported = OperateEditorScene(request, options, imported, error);
    INFO(Describe(error));
    REQUIRE(isImported == true);
    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, options, committed, error) == true);
    // Assembly reads the program back from the committed material description.
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, options, assembled, error) == true);
    uint32 version = 0;
    REQUIRE(core::TryReadLittleEndian<uint32>(
                {assembled.Scene.GetData() + ludus::content::scene_format::MAGIC.size(), sizeof(uint32)},
                version) == true);
    CHECK(version == ludus::content::scene_format::VERSION_11);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(assembled.Scene.GetData(), assembled.Scene.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 1);
    CHECK(decoded.Materials[0].Scattering.Model == ludus::content::scene_format::MaterialModel::Program);
    CHECK(decoded.Materials[0].Program.LobeCount == 1);
    CHECK(decoded.Materials[0].Program.Lobes[0].Operation ==
          ludus::content::scene_format::MaterialLobeOperation::Diffuse);
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("local smoke test: a licensed scene imports through the editor catalog and assembles",
          "[scene_assets][licensed]")
{
    // Env-gated: LUDUS_EDITOR_IMPORT_ENTRY names a licensed glTF/OBJ/pbrt entry file
    // (for example Khronos Sponza). Its directory is the import root.
    const char* entryOrNull = std::getenv("LUDUS_EDITOR_IMPORT_ENTRY");
    if (entryOrNull == nullptr || entryOrNull[0] == '\0')
    {
        SKIP("set LUDUS_EDITOR_IMPORT_ENTRY to a licensed scene entry file");
    }
    const std::filesystem::path entry(entryOrNull);
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    std::filesystem::create_directories(project);
    const std::string root = project.string();
    const std::string sourceText = entry.parent_path().string();
    const std::string entryName = entry.filename().string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = entryName;
    // Match the Editor's bounded four-worker import and source-verification path.
    ludus::foundation::threading::JobSystem importJobs;
    REQUIRE(importJobs.Initialize({ .WorkerCount = 4 }) == ludus::foundation::threading::JobStatus::Ok);
    options.JobsOrNull = &importJobs;
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Licensed", options, level, error));
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    const bool isImported = OperateEditorScene(request, options, imported, error);
    INFO(Describe(error));
    REQUIRE(isImported);
    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, options, committed, error));
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, options, assembled, error));
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(assembled.Scene.GetData(), assembled.Scene.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    usize vertices = 0;
    usize indices = 0;
    for (const ludus::resources::SceneMesh& mesh : decoded.Meshes)
    {
        vertices += mesh.Positions.GetSize();
        indices += mesh.Indices.GetSize();
    }
    UNSCOPED_INFO("assembled " << decoded.Meshes.GetSize() << " meshes, " << vertices << " vertices, " << indices
                               << " indices, " << assembled.Scene.GetSize() << " bytes");
    CHECK(vertices > 0);
    if (entryName == "bistro_cafe.pbrt")
    {
        CHECK(vertices == 2922810);
        usize normalMapped = 0;
        usize masked = 0;
        for (const ludus::resources::SceneMaterial& material : decoded.Materials)
        {
            normalMapped += material.NormalScale > 0.0F ? 1 : 0;
            masked += material.IsAlphaMasked == true ? 1 : 0;
        }
        CHECK(normalMapped == 135);
        CHECK(masked == 17);
        CHECK(indices == 8516880);
        CHECK(assembled.Scene.GetSize() <= MAX_ASSET_BYTES);
        // About 527 records from 1,131 sources: one input map per record took about 59 MiB.
        CHECK(imported.Catalog.GetSize() < MAX_METADATA_BYTES);
    }
    if (entry.filename() == "NewSponza_Main_glTF_003.gltf")
    {
        // Full supplied Intel Main Sponza, through the production import/catalog/
        // assembly path. Neither the former vertex nor triangle ceiling may trim it.
        constexpr usize MAIN_VERTICES = 2046953;
        CHECK(vertices == MAIN_VERTICES);
        CHECK(indices == 11241054);
        const std::string reports = GetResponseMember(assembled.Response, "import_reports");
        CHECK(reports.find("GEOMETRY_DROPPED") == std::string::npos);
        CHECK(reports.find("INSTANCES_DROPPED") == std::string::npos);
    }
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("A scene source's physical camera reaches the World level", "[scene_assets][ludus-scene][physical]")
{
    const std::filesystem::path project = MakeWorkDirectory();
    const std::filesystem::path sourceDirectory = project / "source";
    std::filesystem::create_directories(sourceDirectory);
    {
        std::ofstream file(sourceDirectory / "room.luscene.json", std::ios::binary);
        file << R"({"format": "ludus.scene", "version": 1, "name": "Room",
            "camera": {"eye": [0, 0, 4], "target": [0, 0, 0], "up": [0, 1, 0],
                       "physical": {"lens": {"focal_length_mm": 50, "f_number": 1.4, "focus_distance": 4},
                                    "effects": {"depth_of_field": "physical"}}},
            "materials": [{"name": "Grey", "model": "diffuse", "base_color": [0.5, 0.5, 0.5]}],
            "objects": [{"name": "Triangle", "material": "Grey", "positions": [[0, 0, 0], [1, 0, 0], [0, 1, 0]],
                         "polygons": [[0, 1, 2]]}]})";
        REQUIRE(file.good());
    }
    SequentialUuids counter;
    const UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceEntry = "room.luscene.json";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Room", options, level, error));
    Array<uint8> candidate;
    const bool isImported =
        ImportScene(project.string(), sourceDirectory.string(), ToSpan(level), options, candidate, error);
    INFO(Describe(error));
    REQUIRE(isImported);
    const std::string camera = GetResponseMember(candidate, "camera");
    CAPTURE(camera);
    CHECK(camera.find(R"("focal_length_mm":50.0)") != std::string::npos);
    CHECK(camera.find(R"("f_number":1.4)") != std::string::npos);
    CHECK(camera.find(R"("depth_of_field":"physical")") != std::string::npos);
    // 2 atan(12 / 50) radians, the field of view the bundle stores for readers without physical settings.
    CHECK(camera.find(R"("fov":0.4710)") != std::string::npos);
    CHECK(ValidateLevel(ToSpan(candidate), error));
    std::error_code ignored;
    std::filesystem::remove_all(project, ignored);
}

TEST_CASE("Main Sponza and its curtains fit one assembled World", "[scene_assets][licensed][sponza]")
{
    const char* assetsOrNull = std::getenv("LUDUS_NEW_SPONZA_DIR");
    if (assetsOrNull == nullptr || assetsOrNull[0] == '\0')
    {
        SKIP("set LUDUS_NEW_SPONZA_DIR to the directory containing main_sponza and pkg_a_curtains");
    }
    const std::filesystem::path assets(assetsOrNull);
    const std::filesystem::path project = MakeWorkDirectory();
    const std::string root = project.string();
    SequentialUuids counter;
    const UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    ludus::foundation::threading::JobSystem importJobs;
    REQUIRE(importJobs.Initialize({ .WorkerCount = 4 }) == ludus::foundation::threading::JobStatus::Ok);
    options.JobsOrNull = &importJobs;
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Sponza with curtains", options, level, error));
    const std::filesystem::path entries[] = {
        assets / "main_sponza" / "NewSponza_Main_glTF_003.gltf",
        assets / "pkg_a_curtains" / "NewSponza_Curtains_glTF.gltf",
    };
    std::string startCamera;
    for (const std::filesystem::path& entry : entries)
    {
        REQUIRE(std::filesystem::is_regular_file(entry));
        const std::string source = entry.parent_path().string();
        const std::string name = entry.filename().string();
        options.SourceEntry = name;
        Array<uint8> candidate;
        const bool isImported = ImportScene(root, source, ToSpan(level), options, candidate, error);
        INFO(name << ": " << Describe(error));
        REQUIRE(isImported);
        const std::string camera = GetResponseMember(candidate, "camera");
        REQUIRE(camera.empty() == false);
        if (startCamera.empty() == false)
        {
            CHECK(camera == startCamera);
        }
        startCamera = camera;
        level = Move(candidate);
    }
    Array<uint8> bundle;
    const bool isAssembled = AssembleLevel(root, ToSpan(level), {}, bundle, error);
    INFO(Describe(error));
    REQUIRE(isAssembled);
    namespace format = ludus::content::scene_format;
    CHECK(bundle.GetSize() > format::IMPORT_LIMITS.BundleBytes);
    CHECK(bundle.GetSize() <= format::MAX_ASSEMBLED_BUNDLE_BYTES);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    usize vertices = 0;
    usize indices = 0;
    for (const ludus::resources::SceneMesh& mesh : decoded.Meshes)
    {
        vertices += mesh.Positions.GetSize();
        indices += mesh.Indices.GetSize();
    }
    usize textureBytes = 0;
    for (const ludus::resources::SceneTexture& texture : decoded.Textures)
    {
        textureBytes += texture.Pixels.GetSize();
    }
    UNSCOPED_INFO("assembled " << bundle.GetSize() << " encoded bytes, " << decoded.Bytes() << " decoded bytes, "
                               << textureBytes << " texture bytes");
    constexpr usize MAIN_VERTICES = 2046953;
    constexpr usize MAIN_INDICES = 11241054;
    constexpr usize CURTAIN_VERTICES = 1059862;
    constexpr usize CURTAIN_INDICES = 5992098;
    CHECK(vertices == MAIN_VERTICES + CURTAIN_VERTICES);
    CHECK(indices == MAIN_INDICES + CURTAIN_INDICES);
    CHECK(textureBytes > format::IMPORT_LIMITS.TotalTextureBytes);
    CHECK(textureBytes <= format::MAX_ASSEMBLED_TOTAL_TEXTURE_BYTES);
    std::error_code ignored;
    std::filesystem::remove_all(project, ignored);
}

TEST_CASE("Best-effort catalog records share one source digest and large catalogs still import",
          "[scene_assets][limits]")
{
    // Included parts with distinct materials each keep their own texture, material and mesh
    // (LUSCN version 5), so this import has hundreds of records and over a hundred sources.
    // Repeating the input map in every record grew the catalog with resources x source files:
    // these records would need several MiB, and full Bistro passed MAX_CATALOG_BYTES.
    constexpr int PART_COUNT = 112;
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::create_directories(source / "parts");
    std::ofstream scene(source / "many.pbrt", std::ios::binary);
    scene << "LookAt 0 1 4  0 0 0  0 1 0\nCamera \"perspective\" \"float fov\" [ 45 ]\n"
             "Film \"rgb\" \"integer xresolution\" [ 64 ] \"integer yresolution\" [ 64 ]\n"
             "Sampler \"halton\"\nWorldBegin\nLightSource \"infinite\" \"rgb L\" [ .2 .2 .2 ]\n";
    for (int part = 0; part < PART_COUNT; ++part)
    {
        const std::string name = "parts/part_with_a_descriptive_long_name_" + std::to_string(part) + ".pbrt";
        std::ofstream(source / name, std::ios::binary)
            << "AttributeBegin\nMaterial \"diffuse\" \"rgb reflectance\" [ "
            << static_cast<double>(part + 1) / static_cast<double>(PART_COUNT + 1) << " .5 .4 ]\nTranslate " << part
            << " 0 0\n"
            << "Shape \"trianglemesh\" \"point3 P\" [ -1 0 -1  1 0 -1  1 0 1  -1 0 1 ]\n"
               "  \"integer indices\" [ 0 1 2  0 2 3 ]\nAttributeEnd\n";
        scene << "Include \"" << name << "\"\n";
    }
    scene.close();
    std::ofstream(source / "LICENSE.txt", std::ios::binary) << "CC0 synthetic catalog-size fixture\n";
    const std::string root = project.string();
    const std::string sourceText = source.string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = "many.pbrt";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Many parts", options, level, error));
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    const bool isImported = OperateEditorScene(request, options, imported, error);
    INFO(Describe(error));
    REQUIRE(isImported);
    detail::JsonTree catalog;
    detail::JsonIndex catalogRoot = detail::NO_JSON_NODE;
    content::MessageText message;
    REQUIRE(detail::ParsePythonJson(ToSpan(imported.Catalog), catalog, catalogRoot, message) == true);
    // JsonTree::GetCount does not accept a missing node; require each shape before counting it.
    const detail::JsonIndex resources = catalog.GetMember(catalogRoot, "resources");
    REQUIRE(resources != detail::NO_JSON_NODE);
    REQUIRE(catalog.GetKind(resources) == detail::JsonKind::Object);
    std::string inputsDigest;
    usize inputsBytes = 0;
    for (usize index = 0; index < catalog.GetCount(resources); ++index)
    {
        const detail::JsonIndex record = catalog.GetValue(resources, index);
        if (catalog.IsString(catalog.GetMember(record, "kind"), "scene") == true)
        {
            const std::string manifestBytes =
                ReadWhole(project / std::string(catalog.GetText(catalog.GetMember(record, "path"))));
            detail::JsonTree manifest;
            detail::JsonIndex manifestRoot = detail::NO_JSON_NODE;
            REQUIRE(detail::ParsePythonJson(ToSpan(manifestBytes), manifest, manifestRoot, message) == true);
            const detail::JsonIndex inputs = manifest.GetMember(manifestRoot, "inputs");
            REQUIRE(inputs != detail::NO_JSON_NODE);
            REQUIRE(manifest.GetKind(inputs) == detail::JsonKind::Object);
            REQUIRE(manifest.GetCount(inputs) > static_cast<usize>(PART_COUNT));
            Array<uint8> canonicalInputs;
            REQUIRE(detail::WriteCanonicalJson(manifest, inputs, canonicalInputs) == true);
            inputsDigest = HexOf(ToText(canonicalInputs));
            inputsBytes = canonicalInputs.GetSize();
        }
    }
    REQUIRE(inputsDigest.empty() == false);
    const usize recordCount = catalog.GetCount(resources);
    CHECK(recordCount > 3 * static_cast<usize>(PART_COUNT));
    for (usize index = 0; index < recordCount; ++index)
    {
        INFO(catalog.GetKey(resources, index));
        const detail::JsonIndex build = catalog.GetMember(catalog.GetValue(resources, index), "build");
        REQUIRE(build != detail::NO_JSON_NODE);
        CHECK(catalog.GetMember(build, "source_inputs") == detail::NO_JSON_NODE);
        CHECK(catalog.IsString(catalog.GetMember(build, "source_inputs_sha256"), inputsDigest) == true);
        const detail::JsonIndex schemaNode = catalog.GetMember(build, "schema");
        REQUIRE(schemaNode != detail::NO_JSON_NODE);
        Array<uint8> schema;
        REQUIRE(detail::WriteCanonicalJson(catalog, schemaNode, schema) == true);
        CHECK(ToText(schema) == "2\n");
    }
    // The map repeated per record would pass the 1 MiB metadata limit; one digest each stays far below it.
    CHECK(recordCount * inputsBytes > MAX_METADATA_BYTES);
    CHECK(imported.Catalog.GetSize() < MAX_METADATA_BYTES);
    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, options, committed, error));
    // A catalog beyond the metadata limit (such as one written with per-record input maps)
    // still reads back for assembly.
    {
        std::ofstream file(project / "assets" / "catalog.json", std::ios::binary | std::ios::app);
        const std::string padding(MAX_METADATA_BYTES, ' ');
        file.write(padding.data(), static_cast<std::streamsize>(padding.size()));
        file.close();
        REQUIRE(file.good() == true);
    }
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    EditorSceneResult assembled;
    const bool isAssembled = OperateEditorScene(request, options, assembled, error);
    INFO(Describe(error));
    CHECK(isAssembled);
    CHECK(std::filesystem::file_size(project / "assets" / "catalog.json") > MAX_METADATA_BYTES);

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("Explicit environment selection survives World assembly and guards approved imports",
          "[scene_assets][environment]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::copy(std::filesystem::path(LUDUS_SCENE_IMPORT_FIXTURES_DIR) / "gltf/instanced",
                          source,
                          std::filesystem::copy_options::recursive);
    constexpr usize SAMPLE_COUNT = 3;
    const StaticArray<float32, SAMPLE_COUNT> samples{{125952, 16, 32}};
    const auto writeEnvironment = [&]() {
        std::ofstream stream(source / "sky.pfm", std::ios::binary);
        stream << "PF\n1 1\n-1\n";
        stream.write(reinterpret_cast<const char*>(samples.GetData()), samples.GetSize() * sizeof(samples[0]));
    };
    writeEnvironment();
    const std::string root = project.string();
    const std::string sourceText = source.string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceEntry = "scene.gltf";
    options.EnvironmentFile = "sky.pfm";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Environment", options, level, error) == true);
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::PreviewImport;
    EditorSceneResult preview;
    REQUIRE(OperateEditorScene(request, options, preview, error) == true);
    const std::string digest = GetResponseMember(preview.Response, "source_digest");
    options.ExpectedSourceDigest = digest;
    options.EnvironmentFile = {};
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    CHECK(OperateEditorScene(request, options, imported, error) == false);
    CHECK(error.Code == AssetErrorCode::Conflict);
    options.EnvironmentFile = "sky.pfm";
    const bool isImported = OperateEditorScene(request, options, imported, error);
    INFO(Describe(error));
    REQUIRE(isImported == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(imported.Scene.GetData(), imported.Scene.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Environment.Pixels.GetSize() == 1);
    CHECK(decoded.Environment.Pixels[0] * decoded.Environment.Rgb.X == math::Vector3{125952, 16, 32});
    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    // A map changed after preparation must not publish a different source snapshot.
    std::ofstream(source / "sky.pfm", std::ios::app) << "changed";
    EditorSceneResult committed;
    CHECK(OperateEditorScene(request, options, committed, error) == false);
    CHECK(error.Code == AssetErrorCode::Conflict);
    writeEnvironment();
    REQUIRE(OperateEditorScene(request, options, committed, error) == true);
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, {}, assembled, error) == true);
    REQUIRE(ludus::resources::SceneDefinition::Decode(assembled.Scene.GetData(), assembled.Scene.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    CHECK(decoded.Environment.Pixels[0] * decoded.Environment.Rgb.X == math::Vector3{125952, 16, 32});
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

namespace
{
/// Characters of a lowercase hexadecimal SHA-256, as Editor responses spell digests.
constexpr usize HEX_DIGEST_TEXT_BYTES = 64;

/// Resource ID to artifact key of every record in a project's published catalog.
std::map<std::string, std::string> ReadArtifactKeys(const std::string& root)
{
    Array<uint8> catalog;
    AssetError error;
    REQUIRE(ReadCatalog(root, catalog, error) == true);
    detail::JsonTree tree;
    detail::JsonIndex node = detail::NO_JSON_NODE;
    content::MessageText message;
    REQUIRE(detail::ParsePythonJson(ToSpan(catalog), tree, node, message) == true);
    const detail::JsonIndex resources = tree.GetMember(node, "resources");
    std::map<std::string, std::string> keys;
    for (usize i = 0; i < tree.GetCount(resources); ++i)
    {
        keys.emplace(std::string(tree.GetKey(resources, i)),
                     std::string(tree.GetText(tree.GetMember(tree.GetValue(resources, i), "key"))));
    }
    return keys;
}

/// Turn a project into one made before import options were recorded: drop `settings.import_options`
/// from every build record and recompute the exact keys that depend on it, so the catalog still validates.
void StripRecordedImportOptions(const std::filesystem::path& project)
{
    const std::filesystem::path path = project / "assets/catalog.json";
    const std::string text = ReadWhole(path);
    detail::JsonTree source;
    detail::JsonIndex sourceRoot = detail::NO_JSON_NODE;
    content::MessageText message;
    REQUIRE(detail::ParsePythonJson(ToSpan(text), source, sourceRoot, message) == true);
    detail::JsonTree tree;
    const detail::JsonIndex catalog = tree.CopyFrom(source, sourceRoot);
    const detail::JsonIndex resources = tree.GetMember(catalog, "resources");
    const usize count = tree.GetCount(resources);
    for (usize i = 0; i < count; ++i)
    {
        const detail::JsonIndex build = tree.GetMember(tree.GetValue(resources, i), "build");
        const detail::JsonIndex settings = tree.GetMember(build, "settings");
        // The tree has no member removal, so rebuild the settings without the recorded options.
        const detail::JsonIndex legacy = tree.AddObject();
        for (usize j = 0; j < tree.GetCount(settings); ++j)
        {
            // Adding nodes can move the tree's text storage, so copy each key before the next addition.
            const std::string key(tree.GetKey(settings, j));
            if (key != "import_options")
            {
                const detail::JsonIndex value = tree.CopyFrom(tree, tree.GetValue(settings, j));
                tree.SetMember(legacy, key, value);
            }
        }
        tree.SetMember(build, "settings", legacy);
    }
    // Each pass settles one more dependency level; MAX_DEPENDENCY_DEPTH bounds the chain.
    constexpr usize KEY_PASSES = 10;
    for (usize pass = 0; pass < KEY_PASSES; ++pass)
    {
        for (usize i = 0; i < count; ++i)
        {
            const detail::JsonIndex record = tree.GetValue(resources, i);
            const detail::JsonIndex dependencies = tree.GetMember(record, "dependencies");
            const detail::JsonIndex dependencyKeys = tree.AddObject();
            for (usize j = 0; j < tree.GetCount(dependencies); ++j)
            {
                const std::string child(tree.GetText(tree.GetItem(dependencies, j)));
                const detail::JsonIndex key =
                    tree.CopyFrom(tree, tree.GetMember(tree.GetMember(resources, child), "key"));
                tree.SetMember(dependencyKeys, child, key);
            }
            tree.SetMember(record, "dependency_keys", dependencyKeys);
            detail::JsonTree keyTree;
            const detail::JsonIndex keyRoot = keyTree.AddObject();
            keyTree.SetMember(keyRoot, "schema", keyTree.AddInteger(1));
            keyTree.SetMember(keyRoot, "kind", keyTree.CopyFrom(tree, tree.GetMember(record, "kind")));
            keyTree.SetMember(keyRoot, "content", keyTree.CopyFrom(tree, tree.GetMember(record, "sha256")));
            keyTree.SetMember(keyRoot, "dependencies", keyTree.CopyFrom(tree, dependencies));
            keyTree.SetMember(keyRoot, "dependency_keys", keyTree.CopyFrom(tree, dependencyKeys));
            keyTree.SetMember(keyRoot, "build", keyTree.CopyFrom(tree, tree.GetMember(record, "build")));
            Array<uint8> keyBytes;
            REQUIRE(detail::WriteCanonicalJson(keyTree, keyRoot, keyBytes) == true);
            tree.SetMember(record, "key", tree.AddString(HexOf(ToText(keyBytes))));
        }
    }
    Array<uint8> bytes;
    REQUIRE(tree.IsOk() == true);
    REQUIRE(detail::WriteCanonicalJson(tree, catalog, bytes) == true);
    std::ofstream(path, std::ios::binary | std::ios::trunc) << ToText(bytes);
}

/// Write a one-texel PFM lighting image with the given linear RGB.
void WriteEnvironmentImage(const std::filesystem::path& path, const StaticArray<float32, 3>& rgb)
{
    std::ofstream stream(path, std::ios::binary);
    stream << "PF\n1 1\n-1\n";
    stream.write(reinterpret_cast<const char*>(rgb.GetData()), rgb.GetSize() * sizeof(rgb[0]));
}
} // namespace

TEST_CASE("Reimport starts from the stored import options and reproduces the artifact keys",
          "[scene_assets][environment][reimport]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::copy(std::filesystem::path(LUDUS_SCENE_IMPORT_FIXTURES_DIR) / "gltf/instanced",
                          source,
                          std::filesystem::copy_options::recursive);
    WriteEnvironmentImage(source / "sky.pfm", {{4, 2, 1}});
    WriteEnvironmentImage(source / "dusk.pfm", {{1, 2, 4}});
    const std::string root = project.string();
    const std::string sourceText = source.string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceEntry = "scene.gltf";
    AssetError error;
    Array<uint8> created;
    REQUIRE(CreateLevel("Reimport", options, created, error) == true);

    // Nothing imported yet: a reimport has nothing to start from.
    StoredImportOptions stored;
    REQUIRE(ReadStoredImportOptions(root, sourceText, options, stored, error) == true);
    CHECK(stored.State == StoredImportOptionsState::NotImported);

    options.EnvironmentFile = "sky.pfm";
    Array<uint8> first;
    const bool isImported = ImportScene(root, sourceText, ToSpan(created), options, first, error);
    INFO(Describe(error));
    REQUIRE(isImported == true);
    const std::map<std::string, std::string> firstKeys = ReadArtifactKeys(root);

    // A reimport that passes no options of its own reads the recorded environment back.
    AssetOptions reimport;
    reimport.UuidsOrNull = &uuids;
    reimport.SourceEntry = "scene.gltf";
    REQUIRE(ReadStoredImportOptions(root, sourceText, reimport, stored, error) == true);
    CHECK(stored.State == StoredImportOptionsState::Recorded);
    CHECK(stored.EnvironmentFile.GetView() == "sky.pfm");
    CHECK(stored.IsEnvironmentFound == true);
    CHECK(stored.ImportId.GetView().starts_with("scene/") == true);
    reimport.EnvironmentFile = stored.EnvironmentFile.GetView();
    Array<uint8> second;
    REQUIRE(ImportScene(root, sourceText, ToSpan(first), reimport, second, error) == true);
    CHECK(ReadArtifactKeys(root) == firstKeys);
    Array<uint8> bundle;
    REQUIRE(AssembleLevel(root, ToSpan(second), {}, bundle, error) == true);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Environment.Pixels.GetSize() == 1);
    CHECK(decoded.Environment.Pixels[0] * decoded.Environment.Rgb.X == math::Vector3{4, 2, 1});

    // The stored options also reach the World through every Editor response.
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(second);
    request.Operation = EditorSceneOperation::Assemble;
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, {}, assembled, error) == true);
    const std::string sources = GetResponseMember(assembled.Response, "import_sources");
    CHECK(sources.find(R"("import_options":{"environment_file":"sky.pfm"})") != std::string::npos);
    CHECK(sources.find(R"("importer":"gltf-best-effort-v1")") != std::string::npos);

    // Changing an option previews it, then commits it as the new stored choice.
    reimport.EnvironmentFile = "dusk.pfm";
    request.Operation = EditorSceneOperation::PreviewImport;
    EditorSceneResult preview;
    REQUIRE(OperateEditorScene(request, reimport, preview, error) == true);
    CHECK(GetResponseMember(preview.Response, "import_options") == "{\"environment_file\":\"dusk.pfm\"}\n");
    const std::string digest = GetResponseMember(preview.Response, "source_digest");
    reimport.ExpectedSourceDigest = digest;
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult candidate;
    REQUIRE(OperateEditorScene(request, reimport, candidate, error) == true);
    const std::string candidateLevel = GetResponseMember(candidate.Response, "level");
    const std::string expected = GetResponseMember(candidate.Response, "catalog_expected");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidateLevel);
    request.Catalog = ToSpan(candidate.Catalog);
    request.HasExpected = expected.size() == HEX_DIGEST_TEXT_BYTES;
    request.Expected = expected;
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, reimport, committed, error) == true);
    const std::map<std::string, std::string> changedKeys = ReadArtifactKeys(root);
    CHECK(changedKeys.at(std::string(stored.ImportId.GetView())) !=
          firstKeys.at(std::string(stored.ImportId.GetView())));
    REQUIRE(ReadStoredImportOptions(root, sourceText, options, stored, error) == true);
    CHECK(stored.EnvironmentFile.GetView() == "dusk.pfm");

    // A recorded image that no longer exists cannot be reused silently.
    std::filesystem::remove(source / "dusk.pfm");
    REQUIRE(ReadStoredImportOptions(root, sourceText, options, stored, error) == true);
    CHECK(stored.State == StoredImportOptionsState::Recorded);
    CHECK(stored.EnvironmentFile.GetView() == "dusk.pfm");
    CHECK(stored.IsEnvironmentFound == false);

    // A project made before recorded options reports that, so the caller starts from the defaults.
    StripRecordedImportOptions(project);
    Array<uint8> verified;
    REQUIRE(AssembleLevel(root, ToSpan(candidateLevel), {}, verified, error) == true);
    REQUIRE(ReadStoredImportOptions(root, sourceText, options, stored, error) == true);
    CHECK(stored.State == StoredImportOptionsState::NotRecorded);
    CHECK(stored.EnvironmentFile.IsEmpty() == true);
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    request.HasExpected = false;
    REQUIRE(OperateEditorScene(request, {}, assembled, error) == true);
    CHECK(GetResponseMember(assembled.Response, "import_sources").find(R"("import_options":null)") !=
          std::string::npos);
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

namespace
{
constexpr uint32 SUN_SKY_WIDTH = 512;
constexpr uint32 SUN_SKY_HEIGHT = 256;
/// The texel that holds the whole sun, counted from the top row.
constexpr uint32 SUN_ROW = 64;
constexpr uint32 SUN_COLUMN = 100;

/// Write a constant sky as a PFM with a one-texel sun of the given radiance.
void WriteSunSky(const std::filesystem::path& path, float32 sunRadiance)
{
    std::ofstream stream(path, std::ios::binary);
    stream << "PF\n" << SUN_SKY_WIDTH << " " << SUN_SKY_HEIGHT << "\n-1\n";
    // PFM rows run from the bottom up.
    for (uint32 row = SUN_SKY_HEIGHT; row-- > 0;)
    {
        for (uint32 column = 0; column < SUN_SKY_WIDTH; ++column)
        {
            const float32 radiance = row == SUN_ROW && column == SUN_COLUMN ? sunRadiance : 1;
            const StaticArray<float32, 3> rgb{{radiance, radiance, radiance}};
            stream.write(reinterpret_cast<const char*>(rgb.GetData()), rgb.GetSize() * sizeof(rgb[0]));
        }
    }
}
} // namespace

TEST_CASE("A separated environment sun survives import, save, assembly and reimport",
          "[scene_assets][environment][reimport]")
{
    constexpr float32 SUN_RADIANCE = 100000;
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::copy(std::filesystem::path(LUDUS_SCENE_IMPORT_FIXTURES_DIR) / "gltf/instanced",
                          source,
                          std::filesystem::copy_options::recursive);
    WriteSunSky(source / "sky.pfm", SUN_RADIANCE);
    const std::string root = project.string();
    const std::string sourceText = source.string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceEntry = "scene.gltf";
    options.EnvironmentFile = "sky.pfm";
    AssetError error;
    Array<uint8> created;
    REQUIRE(CreateLevel("Sun", options, created, error) == true);

    // The preview names the light it would add, and its digest also covers the option.
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(created);
    request.Operation = EditorSceneOperation::PreviewImport;
    EditorSceneResult preview;
    REQUIRE(OperateEditorScene(request, options, preview, error) == true);
    const std::string plainDigest = GetResponseMember(preview.Response, "source_digest");
    options.ShouldSeparateSun = true;
    REQUIRE(OperateEditorScene(request, options, preview, error) == true);
    CHECK(GetResponseMember(preview.Response, "source_digest") != plainDigest);
    CHECK(GetResponseMember(preview.Response, "import_options") ==
          "{\"environment_file\":\"sky.pfm\",\"separate_environment_sun\":true}\n");
    CHECK(GetResponseMember(preview.Response, "report").find(R"("outcome":"separated")") != std::string::npos);

    Array<uint8> first;
    const bool isImported = ImportScene(root, sourceText, ToSpan(created), options, first, error);
    INFO(Describe(error));
    REQUIRE(isImported == true);
    const std::map<std::string, std::string> firstKeys = ReadArtifactKeys(root);
    const auto assemble = [&](const Array<uint8>& level, ludus::resources::SceneDefinition& outScene) {
        Array<uint8> bundle;
        const bool isAssembled = AssembleLevel(root, ToSpan(level), {}, bundle, error);
        INFO(Describe(error));
        REQUIRE(isAssembled == true);
        REQUIRE(ludus::resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), outScene) ==
                ludus::resources::Status::Ok);
    };
    // The source file has two lights of its own; the separated sun follows them.
    constexpr usize SOURCE_LIGHTS = 2;
    ludus::resources::SceneDefinition scene;
    assemble(first, scene);
    REQUIRE(scene.Lights.GetSize() == SOURCE_LIGHTS + 1);
    const ludus::resources::SceneLight sun = scene.Lights[SOURCE_LIGHTS];
    CHECK(sun.Kind == ludus::resources::SceneLightKind::Directional);
    CHECK(sun.IsEnabled == true);
    CHECK(sun.AngularRadiusRadians > 0);
    CHECK(sun.DirectionWorld.Y < 0);
    REQUIRE(scene.Environment.Pixels.GetSize() == usize{SUN_SKY_WIDTH} * SUN_SKY_HEIGHT);
    CHECK(scene.Environment.Pixels[usize{SUN_ROW} * SUN_SKY_WIDTH + SUN_COLUMN] == scene.Environment.Pixels[0]);

    // Reimporting with the stored options rebuilds the same artifacts and the same light.
    StoredImportOptions stored;
    REQUIRE(ReadStoredImportOptions(root, sourceText, options, stored, error) == true);
    CHECK(stored.State == StoredImportOptionsState::Recorded);
    CHECK(stored.ShouldSeparateSun == true);
    AssetOptions reimport;
    reimport.UuidsOrNull = &uuids;
    reimport.SourceEntry = "scene.gltf";
    reimport.EnvironmentFile = stored.EnvironmentFile.GetView();
    reimport.ShouldSeparateSun = stored.ShouldSeparateSun;
    Array<uint8> second;
    REQUIRE(ImportScene(root, sourceText, ToSpan(first), reimport, second, error) == true);
    CHECK(ReadArtifactKeys(root) == firstKeys);
    assemble(second, scene);
    REQUIRE(scene.Lights.GetSize() == SOURCE_LIGHTS + 1);
    CHECK(scene.Lights[SOURCE_LIGHTS].SourceId == sun.SourceId);

    // Turning the option off restores the whole sky and removes the light.
    reimport.ShouldSeparateSun = false;
    Array<uint8> third;
    REQUIRE(ImportScene(root, sourceText, ToSpan(second), reimport, third, error) == true);
    assemble(third, scene);
    CHECK(scene.Lights.GetSize() == SOURCE_LIGHTS);
    CHECK(scene.Environment.Pixels[usize{SUN_ROW} * SUN_SKY_WIDTH + SUN_COLUMN].X * scene.Environment.Rgb.X ==
          SUN_RADIANCE);
    REQUIRE(ReadStoredImportOptions(root, sourceText, options, stored, error) == true);
    CHECK(stored.ShouldSeparateSun == false);

    // A whole-folder import has no scene entry whose lighting could change.
    options.SourceEntry = {};
    options.EnvironmentFile = {};
    CHECK(ImportScene(root, sourceText, ToSpan(third), options, second, error) == false);
    CHECK(error.Code == AssetErrorCode::UnsupportedScene);
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("A confirmed import must match the approved preview", "[scene_assets]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    WriteBestEffortSource(source, "room.pbrt");
    const std::string root = project.string();
    const std::string sourceText = source.string();
    CountingEntropy entropy;
    const identity::EntropySource entropySource = entropy.GetSource();
    AssetOptions options;
    options.EntropyOrNull = &entropySource;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = "room.pbrt";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Preview token", options, level, error));
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::PreviewImport;
    EditorSceneResult preview;
    INFO(Describe(error));
    REQUIRE(OperateEditorScene(request, options, preview, error));
    const std::string digest = GetResponseMember(preview.Response, "source_digest");
    REQUIRE(digest.size() == 64); // hexadecimal SHA-256

    request.Operation = EditorSceneOperation::Import;
    options.ExpectedSourceDigest = digest;
    EditorSceneResult matching;
    CHECK(OperateEditorScene(request, options, matching, error) == true);

    std::ofstream(source / "room.pbrt", std::ios::app) << "# edited after the preview\n";
    EditorSceneResult stale;
    CHECK(OperateEditorScene(request, options, stale, error) == false);
    CHECK(error.Code == AssetErrorCode::Conflict);

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("Two pbrt entries in one directory keep separate origins", "[scene_assets]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    WriteBestEffortSource(source, "room.pbrt");
    WriteBestEffortSource(source, "hall.pbrt");
    const std::string root = project.string();
    const std::string sourceText = source.string();
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    AssetError error;
    Array<uint8> created;
    REQUIRE(CreateLevel("Two entries", options, created, error));
    std::string level(reinterpret_cast<const char*>(created.GetData()), created.GetSize());
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    for (const std::string_view entry : {std::string_view("room.pbrt"), std::string_view("hall.pbrt")})
    {
        options.SourceEntry = entry;
        request.Operation = EditorSceneOperation::Import;
        request.Level = ToSpan(level);
        request.Catalog = {};
        EditorSceneResult imported;
        INFO(Describe(error));
        REQUIRE(OperateEditorScene(request, options, imported, error));
        level = GetResponseMember(imported.Response, "level");
        const std::string expected = GetResponseMember(imported.Response, "catalog_expected");
        request.Operation = EditorSceneOperation::CommitImport;
        request.Level = ToSpan(level);
        request.Catalog = ToSpan(imported.Catalog);
        request.HasExpected = expected.size() == 64;
        request.Expected = expected;
        EditorSceneResult committed;
        const bool isCommitted = OperateEditorScene(request, options, committed, error);
        INFO(Describe(error));
        REQUIRE(isCommitted);
        request.HasExpected = false;
    }
    // Each entry got its own logical scene rather than replacing the first.
    const usize importsAt = level.find("\"imports\":[");
    REQUIRE(importsAt != std::string::npos);
    const std::string imports = level.substr(importsAt, level.find(']', importsAt) - importsAt);
    CHECK(imports.find(',') != std::string::npos);

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("scene-v4.pbrt preserves materials and falls back only on profile rejection", "[scene_assets]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    std::filesystem::create_directories(project);
    const std::string root = project.string();
    AssetOptions options;
    options.SourceEntry = "scene-v4.pbrt";
    AssetError error;
    EditorSceneRequest request;
    request.Root = root;
    request.Operation = EditorSceneOperation::PreviewImport;

    const std::string reference = std::string(GOLDENS) + "/source";
    request.Source = reference;
    EditorSceneResult kept;
    INFO(Describe(error));
    REQUIRE(OperateEditorScene(request, options, kept, error));
    CHECK(GetResponseMember(kept.Response, "profile") == MATERIAL_PROFILE);
    CHECK(ToText(kept.Response).find("reference_rejection") == std::string::npos);

    const std::filesystem::path general = work / "general";
    WriteBestEffortSource(general, "scene-v4.pbrt");
    const std::string generalText = general.string();
    request.Source = generalText;
    EditorSceneResult fallback;
    REQUIRE(OperateEditorScene(request, options, fallback, error));
    CHECK(GetResponseMember(fallback.Response, "profile") == "pbrt-best-effort-v1");
    CHECK(ToText(fallback.Response).find("\"reference_rejection\":") != std::string::npos);

    // An empty entry is the unchanged reference behaviour: no fallback.
    options.SourceEntry = {};
    EditorSceneResult rejected;
    CHECK(OperateEditorScene(request, options, rejected, error) == false);
    CHECK(error.Code == AssetErrorCode::UnsupportedScene);

    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

namespace
{
namespace format = ludus::content::scene_format;
namespace resources = ludus::resources;
constexpr usize TRIANGLE_VERTICES = 3;
constexpr usize AUTHORED_VERTEX_COMPONENTS = 10;
constexpr uint64 TEST_AREA_SOURCE = 0xf1234567abcdef01ULL;
constexpr uint64 TEST_LIGHT_SOURCE = 0xfedcba9876543210ULL;

struct LightingFixtureProfile final
{
    uint32 Version = format::VERSION_3;
    uint32 EnvironmentWidth = 2;
    uint32 LightCount = 1;
    float64 EnvironmentScale = 2;
};

bool CookLightingFixture(std::string_view source,
                         CookResult& outResult,
                         CookError& outError,
                         const Cancellation* cancelOrNull,
                         const LightingFixtureProfile& profile) noexcept
{
    if (Cook(source, outResult, outError, cancelOrNull) == false)
    {
        return false;
    }
    outResult.Bundle.Clear();
    detail::ByteWriter writer(outResult.Bundle);
    writer.Append(format::MAGIC);
    writer.AppendUint32(profile.Version);
    writer.AppendUint32(1);
    writer.AppendUint32(1);
    writer.AppendUint32(0);
    writer.AppendUint32(1);
    // Eye, target, up, vertical FOV.
    constexpr StaticArray<float64, AUTHORED_VERTEX_COMPONENTS> CAMERA{0, 0, 3, 0, 0, 0, 0, 1, 0, 1};
    for (const float64 value : CAMERA)
    {
        writer.AppendFloat32(value);
    }
    writer.AppendUint32(format::NO_TEXTURE);
    writer.AppendUint32(format::ADDRESS_CLAMP);
    writer.AppendFloat32(0);
    writer.AppendFloat32(.5);
    writer.AppendFloat32(1);
    writer.AppendFloat32(2);
    writer.AppendFloat32(3);
    if (format::HasLightingRecords(profile.Version) == true)
    {
        writer.AppendUint32(format::EMISSION_TWO_SIDED | format::EMISSION_HAS_POWER);
        writer.AppendUint32(static_cast<uint32>(TEST_AREA_SOURCE));
        writer.AppendUint32(static_cast<uint32>(TEST_AREA_SOURCE >> 32));
        writer.AppendFloat32(9);
        if (format::HasMaterialAlpha(profile.Version) == true)
        {
            writer.AppendUint32(format::ALPHA_OPAQUE);
            writer.AppendFloat32(0);
        }
        if (format::HasSurfaceMaps(profile.Version) == true)
        {
            writer.AppendUint32(format::NO_TEXTURE);
            writer.AppendUint32(format::NO_TEXTURE);
            writer.AppendFloat32(0);
        }
        else
        {
            writer.AppendUint32(0);
        }
    }
    writer.AppendUint32(TRIANGLE_VERTICES);
    writer.AppendUint32(TRIANGLE_VERTICES);
    constexpr StaticArray<StaticArray<float64, AUTHORED_VERTEX_COMPONENTS>, TRIANGLE_VERTICES> VERTICES{
        StaticArray<float64, AUTHORED_VERTEX_COMPONENTS>{0, 0, 0, 0, 0, 1, 0, 0, .25, .25},
        StaticArray<float64, AUTHORED_VERTEX_COMPONENTS>{1, 0, 0, 0, 0, 1, 1, 0, .5, .25},
        StaticArray<float64, AUTHORED_VERTEX_COMPONENTS>{0, 1, 0, 0, 0, 1, 0, 1, .25, .5}};
    for (const StaticArray<float64, AUTHORED_VERTEX_COMPONENTS>& vertex : VERTICES)
    {
        const usize components = format::HasStoredBakeCoordinates(profile.Version) == true ? AUTHORED_VERTEX_COMPONENTS
                                                                                           : format::VERTEX_COMPONENTS;
        for (usize i = 0; i < components; ++i)
        {
            writer.AppendFloat32(vertex[i]);
        }
        if (format::HasSurfaceMaps(profile.Version) == true)
        {
            // Tangent +x with positive handedness.
            for (const float64 component : {1.0, 0.0, 0.0, 1.0})
            {
                writer.AppendFloat32(component);
            }
        }
    }
    writer.AppendUint32(0);
    writer.AppendUint32(1);
    writer.AppendUint32(2);
    writer.AppendUint32(0);
    writer.AppendUint32(0);
    for (usize i = 0; i < format::OBJECT_TRANSFORM_COMPONENTS; ++i)
    {
        writer.AppendFloat32(i == 0 || i == 4 || i == 8 ? 1 : 0);
    }
    if (format::HasLightingRecords(profile.Version) == true)
    {
        writer.AppendUint32(17);
        writer.AppendUint32(0xf0000000U);
        writer.AppendUint32(format::LIGHTING_PROFILE_REC709_PHOTOMETRIC);
        writer.AppendUint32(profile.LightCount);
        writer.AppendUint32(profile.EnvironmentWidth);
        writer.AppendUint32(profile.EnvironmentWidth == 0 ? 0 : 1);
        for (usize channel = 0; channel < 3; ++channel)
        {
            writer.AppendFloat32(profile.EnvironmentScale);
        }
        for (usize i = 0; i < profile.LightCount; ++i)
        {
            const uint64 sourceId = TEST_LIGHT_SOURCE + i;
            writer.AppendUint32(static_cast<uint32>(sourceId));
            writer.AppendUint32(static_cast<uint32>(sourceId >> 32));
            writer.AppendUint32(format::LIGHT_POINT);
            writer.AppendUint32(format::LIGHT_ENABLED);
            constexpr usize LIGHT_FLOATS = 12;
            constexpr StaticArray<float64, LIGHT_FLOATS> VALUES{3, 4, 5, 1, 2, 3, 0, -1, 0, 10, 1, .5};
            for (const float64 value : VALUES)
            {
                writer.AppendFloat32(value);
            }
        }
        for (usize pixel = 0; pixel < profile.EnvironmentWidth; ++pixel)
        {
            for (usize channel = 0; channel < 3; ++channel)
            {
                writer.AppendFloat32(static_cast<float64>(pixel + channel + 1));
            }
        }
    }
    return writer.IsOk();
}

bool CookV3(std::string_view source,
            CookResult& outResult,
            CookError& outError,
            const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source, outResult, outError, cancelOrNull, {});
}
bool CookV4(std::string_view source,
            CookResult& outResult,
            CookError& outError,
            const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source, outResult, outError, cancelOrNull, { .Version = format::VERSION_4 });
}
bool CookV6(std::string_view source,
            CookResult& outResult,
            CookError& outError,
            const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source, outResult, outError, cancelOrNull, { .Version = format::VERSION_6 });
}
bool CookV2(std::string_view source,
            CookResult& outResult,
            CookError& outError,
            const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source, outResult, outError, cancelOrNull, { .Version = format::VERSION_2 });
}
bool CookConstant(std::string_view source,
                  CookResult& outResult,
                  CookError& outError,
                  const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source, outResult, outError, cancelOrNull, { .EnvironmentWidth = 0 });
}
bool CookOtherDimensions(std::string_view source,
                         CookResult& outResult,
                         CookError& outError,
                         const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source, outResult, outError, cancelOrNull, { .EnvironmentWidth = 1 });
}
bool CookManyLights(std::string_view source,
                    CookResult& outResult,
                    CookError& outError,
                    const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source,
                               outResult,
                               outError,
                               cancelOrNull,
                               { .EnvironmentWidth = 0, .LightCount = format::MAX_LIGHTS });
}
bool CookHighEnvironment(std::string_view source,
                         CookResult& outResult,
                         CookError& outError,
                         const Cancellation* cancelOrNull) noexcept
{
    return CookLightingFixture(source,
                               outResult,
                               outError,
                               cancelOrNull,
                               { .EnvironmentWidth = 0, .LightCount = 0, .EnvironmentScale = 6000 });
}

resources::SceneDefinition DecodeAssembled(const std::string& root, const Array<uint8>& level)
{
    Array<uint8> bytes;
    AssetError error;
    INFO(Describe(error));
    REQUIRE(AssembleLevel(root, ToSpan(level), {}, bytes, error));
    resources::SceneDefinition scene;
    REQUIRE(resources::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), scene) == resources::Status::Ok);
    return scene;
}
} // namespace

TEST_CASE("V3 lighting artifacts survive save reopen publish and relocation", "[scene_assets][lighting]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetOptions options = golden.Options;
    options.CookOrNull = CookV3;
    options.SourceOrigin = "/lighting/first";
    Array<uint8> empty;
    AssetError error;
    REQUIRE(CreateLevel("Lighting", options, empty, error));
    Array<uint8> level;
    INFO(Describe(error));
    REQUIRE(ImportScene(root, golden.Source, ToSpan(empty), options, level, error));
    const resources::SceneDefinition scene = DecodeAssembled(root, level);
    REQUIRE(scene.Lights.GetSize() == 1);
    CHECK(scene.Lights[0].SourceId != 0);
    CHECK(scene.Lights[0].IntensityRgb.Y == 4);
    CHECK(scene.Lights[0].PositionWorld.Z == 3);
    CHECK(scene.Environment.Width == 2);
    CHECK(scene.Environment.Pixels[0].X * scene.Environment.Rgb.X == 2);
    CHECK(scene.Environment.Pixels[1].Z * scene.Environment.Rgb.Z == 8);
    CHECK(scene.Materials[0].AreaSourceId != 0);
    CHECK(scene.Materials[0].IsEmissionTwoSided == true);
    CHECK(scene.Materials[0].HasEmissionPower == true);
    CHECK(scene.Materials[0].EmissionPower == 9);
    CHECK(scene.Meshes[0].BakeTexcoords[1].X == .5F);
    CHECK(scene.Objects[0].SourceId != 0);
    Array<uint8> saved;
    REQUIRE(SaveLevel(root, "scenes/lighting.lulevel", ToSpan(level), nullptr, saved, error));
    Array<uint8> reopened;
    REQUIRE(OpenLevel(root, "scenes/lighting.lulevel", reopened, error));
    Array<uint8> before;
    Array<uint8> after;
    REQUIRE(AssembleLevel(root, ToSpan(level), {}, before, error));
    REQUIRE(AssembleLevel(root, ToSpan(reopened), {}, after, error));
    CHECK(ToText(before) == ToText(after));
    const std::filesystem::path relocated = golden.Work / "relocated";
    std::filesystem::copy(golden.Project, relocated, std::filesystem::copy_options::recursive);
    REQUIRE(AssembleLevel(relocated.string(), ToSpan(reopened), {}, after, error));
    CHECK(ToText(before) == ToText(after));
    Array<uint8> published;
    REQUIRE(PublishLevel(root,
                         ToSpan(level),
                         (golden.Work / "lighting-release").string(),
                         DumpLayout::Canonical,
                         published,
                         error));
    CHECK(ReadTree(golden.Work / "lighting-release").empty() == false);
    CHECK(ToText(before) == ReadWhole(golden.Work / "lighting-release/scene.luscn"));
    Array<uint8> catalog;
    REQUIRE(ReadCatalog(root, catalog, error));
    CHECK(ToText(catalog).find("lighting/") != std::string::npos);
    CHECK(ToText(catalog).find("portable-rgba8-f32-le-v3") != std::string::npos);
    const std::string exactEmitter = "\"area_source_id\":[" + std::to_string(static_cast<uint32>(TEST_AREA_SOURCE)) +
                                     "," + std::to_string(static_cast<uint32>(TEST_AREA_SOURCE >> 32)) + "]";
    bool hasExactEmitter = false;
    for (const std::pair<const std::string, std::string>& artifact : ReadTree(golden.Project / "assets/objects"))
    {
        hasExactEmitter = hasExactEmitter == true || artifact.second.find(exactEmitter) != std::string::npos;
    }
    CHECK(hasExactEmitter == true);
    Array<uint8> reimported;
    REQUIRE(ImportScene(root, golden.Source, ToSpan(level), options, reimported, error));
    const resources::SceneDefinition repeated = DecodeAssembled(root, reimported);
    CHECK(repeated.Lights.GetSize() == 1);
    CHECK(repeated.Lights[0].SourceId == scene.Lights[0].SourceId);
    CHECK(repeated.Objects.GetSize() == 2);
    CHECK(repeated.Objects[0].SourceId == scene.Objects[0].SourceId);
    CHECK(repeated.Objects[0].SourceId != repeated.Objects[1].SourceId);
    CHECK(repeated.Materials[0].AreaSourceId == scene.Materials[0].AreaSourceId);
}

TEST_CASE("World emission mode override preserves authored RGB and restores the physical emitter",
          "[scene_assets][lighting]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetOptions options = golden.Options;
    options.CookOrNull = CookV3;
    options.SourceOrigin = "/lighting/emission-mode";
    AssetError error;
    Array<uint8> empty;
    Array<uint8> level;
    REQUIRE(CreateLevel("Emission mode", options, empty, error) == true);
    REQUIRE(ImportScene(root, golden.Source, ToSpan(empty), options, level, error) == true);
    const resources::SceneDefinition physical = DecodeAssembled(root, level);
    REQUIRE(physical.Objects.GetSize() == 1);
    const resources::SceneMaterial& original = physical.Materials[physical.Objects[0].Material];
    REQUIRE(original.AreaSourceId != 0);
    REQUIRE(original.HasEmissionPower == true);

    std::string placed = ToText(level);
    const usize slot = placed.find(R"("transform":[)");
    REQUIRE(slot != std::string::npos);
    placed.insert(slot, R"("emission_mode":"display_only",)");
    Array<uint8> bytes;
    REQUIRE(AssembleLevel(root, ToSpan(placed), {}, bytes, error) == true);
    resources::SceneDefinition display;
    REQUIRE(resources::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), display) == resources::Status::Ok);
    REQUIRE(display.Objects.GetSize() == 1);
    const resources::SceneMaterial& lens = display.Materials[display.Objects[0].Material];
    CHECK(lens.IsEmissionDisplayOnly == true);
    CHECK(lens.AreaSourceId == 0);
    CHECK(lens.HasEmissionPower == false);
    CHECK(lens.EmissionPower == 0);
    CHECK(lens.Emission == original.Emission);
    CHECK(lens.IsEmissionTwoSided == original.IsEmissionTwoSided);
    CHECK(display.Lights.GetSize() == physical.Lights.GetSize());
    CHECK(original.IsEmissionDisplayOnly == false);

    placed.replace(placed.find("display_only"), std::string_view("display_only").size(), "physical");
    REQUIRE(AssembleLevel(root, ToSpan(placed), {}, bytes, error) == true);
    resources::SceneDefinition restored;
    REQUIRE(resources::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), restored) == resources::Status::Ok);
    CHECK(restored.Materials[restored.Objects[0].Material].AreaSourceId == original.AreaSourceId);
}

TEST_CASE("Multiple lighting imports scope IDs sum environments and upgrade legacy meshes", "[scene_assets][lighting]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetOptions options = golden.Options;
    options.CookOrNull = CookV3;
    options.SourceOrigin = "/lighting/a";
    AssetError error;
    Array<uint8> empty;
    Array<uint8> first;
    Array<uint8> second;
    REQUIRE(CreateLevel("Mixed", options, empty, error));
    REQUIRE(ImportScene(root, golden.Source, ToSpan(empty), options, first, error));
    options.SourceOrigin = "/lighting/b";
    REQUIRE(ImportScene(root, golden.Source, ToSpan(first), options, second, error));
    const resources::SceneDefinition pair = DecodeAssembled(root, second);
    REQUIRE(pair.Lights.GetSize() == 2);
    CHECK(pair.Lights[0].SourceId != pair.Lights[1].SourceId);
    CHECK(pair.Materials[0].AreaSourceId != pair.Materials[1].AreaSourceId);
    CHECK(pair.Objects[0].SourceId != pair.Objects[1].SourceId);
    CHECK(pair.Environment.Pixels[0].X * pair.Environment.Rgb.X == 4);
    options.SourceOrigin = "/lighting/c";
    options.CookOrNull = CookConstant;
    Array<uint8> third;
    REQUIRE(ImportScene(root, golden.Source, ToSpan(second), options, third, error));
    const resources::SceneDefinition mixedEnvironment = DecodeAssembled(root, third);
    CHECK(mixedEnvironment.Environment.Pixels[0].X * mixedEnvironment.Environment.Rgb.X == 6);
    options.SourceOrigin = "/lighting/legacy";
    options.CookOrNull = CookV2;
    Array<uint8> mixed;
    REQUIRE(ImportScene(root, golden.Source, ToSpan(third), options, mixed, error));
    const resources::SceneDefinition upgraded = DecodeAssembled(root, mixed);
    CHECK(upgraded.Lights.GetSize() == 3);
    CHECK(upgraded.Objects.GetSize() == 4);
    for (const resources::SceneMesh& mesh : upgraded.Meshes)
    {
        CHECK(mesh.BakeTexcoords.GetSize() == TRIANGLE_VERTICES);
    }
    Array<uint8> catalogBefore;
    REQUIRE(ReadCatalog(root, catalogBefore, error));
    options.CookOrNull = CookOtherDimensions;
    options.SourceOrigin = "/lighting/incompatible";
    CHECK_FALSE(ImportScene(root, golden.Source, ToSpan(first), options, mixed, error));
    Array<uint8> catalogAfter;
    REQUIRE(ReadCatalog(root, catalogAfter, error));
    CHECK(ToText(catalogBefore) == ToText(catalogAfter));
}

TEST_CASE("A version 4 import upgrades the assembled level and drops stored v3 bake coordinates",
          "[scene_assets][lighting]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetOptions options = golden.Options;
    options.CookOrNull = CookV3;
    options.SourceOrigin = "/indexed/v3";
    AssetError error;
    Array<uint8> empty;
    Array<uint8> first;
    Array<uint8> second;
    Array<uint8> third;
    REQUIRE(CreateLevel("Indexed", options, empty, error));
    INFO(Describe(error));
    REQUIRE(ImportScene(root, golden.Source, ToSpan(empty), options, first, error));
    CHECK(DecodeAssembled(root, first).Meshes[0].BakeTexcoords.GetSize() == TRIANGLE_VERTICES);
    options.CookOrNull = CookV2;
    options.SourceOrigin = "/indexed/legacy";
    REQUIRE(ImportScene(root, golden.Source, ToSpan(first), options, second, error));
    options.CookOrNull = CookV4;
    options.SourceOrigin = "/indexed/v4";
    REQUIRE(ImportScene(root, golden.Source, ToSpan(second), options, third, error));
    Array<uint8> bytes;
    REQUIRE(AssembleLevel(root, ToSpan(third), {}, bytes, error));
    REQUIRE(bytes.GetSize() > format::MAGIC.size() + sizeof(uint32));
    uint32 version = 0;
    REQUIRE(
        ludus::foundation::core::TryReadLittleEndian<uint32>({bytes.GetData() + format::MAGIC.size(), sizeof(uint32)},
                                                             version) == true);
    CHECK(version == format::VERSION_4);
    const resources::SceneDefinition upgraded = DecodeAssembled(root, third);
    CHECK(upgraded.Meshes.GetSize() == 3);
    CHECK(upgraded.Lights.GetSize() == 2);
    CHECK(upgraded.Objects.GetSize() == 3);
    for (const resources::SceneMesh& mesh : upgraded.Meshes)
    {
        CHECK(mesh.BakeTexcoords.IsEmpty() == true);
        CHECK(mesh.Positions.GetSize() == TRIANGLE_VERTICES);
        CHECK(mesh.Normals[0].Z == 1);
    }
    Array<uint8> catalog;
    REQUIRE(ReadCatalog(root, catalog, error));
    CHECK(ToText(catalog).find("portable-rgba8-f32-le-v4") != std::string::npos);
    Array<uint8> saved;
    REQUIRE(SaveLevel(root, "scenes/indexed.lulevel", ToSpan(third), nullptr, saved, error));
    Array<uint8> reopened;
    REQUIRE(OpenLevel(root, "scenes/indexed.lulevel", reopened, error));
    Array<uint8> after;
    REQUIRE(AssembleLevel(root, ToSpan(reopened), {}, after, error));
    CHECK(ToText(bytes) == ToText(after));
    Array<uint8> published;
    REQUIRE(PublishLevel(root,
                         ToSpan(third),
                         (golden.Work / "indexed-release").string(),
                         DumpLayout::Canonical,
                         published,
                         error));
    CHECK(ToText(bytes) == ReadWhole(golden.Work / "indexed-release/scene.luscn"));
}

TEST_CASE("A version 6 import gives older mesh parts absent tangents in the assembled level",
          "[scene_assets][lighting]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetOptions options = golden.Options;
    options.CookOrNull = CookV3;
    options.SourceOrigin = "/tangents/v3";
    AssetError error;
    Array<uint8> empty;
    Array<uint8> first;
    Array<uint8> second;
    Array<uint8> third;
    REQUIRE(CreateLevel("Tangents", options, empty, error));
    INFO(Describe(error));
    REQUIRE(ImportScene(root, golden.Source, ToSpan(empty), options, first, error));
    options.CookOrNull = CookV2;
    options.SourceOrigin = "/tangents/legacy";
    REQUIRE(ImportScene(root, golden.Source, ToSpan(first), options, second, error));
    options.CookOrNull = CookV6;
    options.SourceOrigin = "/tangents/v6";
    REQUIRE(ImportScene(root, golden.Source, ToSpan(second), options, third, error));
    Array<uint8> bytes;
    REQUIRE(AssembleLevel(root, ToSpan(third), {}, bytes, error));
    uint32 version = 0;
    REQUIRE(
        ludus::foundation::core::TryReadLittleEndian<uint32>({bytes.GetData() + format::MAGIC.size(), sizeof(uint32)},
                                                             version) == true);
    CHECK(version == format::VERSION_6);
    const resources::SceneDefinition upgraded = DecodeAssembled(root, third);
    REQUIRE(upgraded.Meshes.GetSize() == 3);
    usize framed = 0;
    for (const resources::SceneMesh& mesh : upgraded.Meshes)
    {
        CHECK(mesh.BakeTexcoords.IsEmpty() == true);
        REQUIRE(mesh.Tangents.GetSize() == TRIANGLE_VERTICES);
        CHECK(mesh.Normals[0].Z == 1);
        framed += mesh.Tangents[0].W == 1 && mesh.Tangents[0].X == 1 ? 1 : 0;
        if (mesh.Tangents[0].W == 0)
        {
            CHECK(mesh.Tangents[0].X == 0);
        }
    }
    CHECK(framed == 1);
    Array<uint8> catalog;
    REQUIRE(ReadCatalog(root, catalog, error));
    CHECK(ToText(catalog).find("portable-rgba8-f32-le-v6") != std::string::npos);
}

TEST_CASE("Combined authored light and environment overflow rejects catalog publication", "[scene_assets][lighting]")
{
    GoldenProject golden;
    AssetOptions options = golden.Options;
    AssetError error;
    Array<uint8> empty;
    REQUIRE(CreateLevel("Capacity", options, empty, error));
    for (const bool useLights : {false, true})
    {
        options.CookOrNull = useLights == true ? CookManyLights : CookHighEnvironment;
        options.SourceOrigin = useLights == true ? "/many/a" : "/energy/a";
        Array<uint8> first;
        REQUIRE(ImportScene(golden.Project.string(), golden.Source, ToSpan(empty), options, first, error));
        Array<uint8> catalogBefore;
        REQUIRE(ReadCatalog(golden.Project.string(), catalogBefore, error));
        options.SourceOrigin = useLights == true ? "/many/b" : "/energy/b";
        Array<uint8> rejected;
        CHECK_FALSE(ImportScene(golden.Project.string(), golden.Source, ToSpan(first), options, rejected, error));
        Array<uint8> catalogAfter;
        REQUIRE(ReadCatalog(golden.Project.string(), catalogAfter, error));
        CHECK(ToText(catalogBefore) == ToText(catalogAfter));
    }
}

namespace
{
enum class LightingCorruption : uint8
{
    ReservedMaterial,
    BakeCoordinates,
    NonfiniteLight,
    EqualCone,
    InnerBoundary,
    OuterBoundary,
    Dimensions,
    Truncated,
};

template <LightingCorruption Corruption>
bool CookCorruptLighting(std::string_view source,
                         CookResult& outResult,
                         CookError& outError,
                         const Cancellation* cancelOrNull) noexcept
{
    if (CookV3(source, outResult, outError, cancelOrNull) == false)
    {
        return false;
    }
    // One branch per instantiation, so MSVC sees no unreachable code after a return (C4702).
    if constexpr (Corruption == LightingCorruption::Truncated)
    {
        return outResult.Bundle.TryResize(outResult.Bundle.GetSize() - 1);
    }
    else
    {
        constexpr usize MESH_OFFSET = sizeof(format::Header) + sizeof(format::MaterialRecordV3);
        constexpr usize OBJECT_OFFSET = MESH_OFFSET + sizeof(format::MeshRecord) +
                                        TRIANGLE_VERTICES * sizeof(format::VertexRecordV3) +
                                        TRIANGLE_VERTICES * sizeof(uint32);
        constexpr usize LIGHTING_OFFSET = OBJECT_OFFSET + sizeof(format::ObjectRecordV3);
        usize offset = 0;
        uint32 word = 0;
        if constexpr (Corruption == LightingCorruption::ReservedMaterial)
        {
            offset = sizeof(format::Header) + sizeof(format::MaterialRecordV3) - sizeof(uint32);
            word = 1;
        }
        else if constexpr (Corruption == LightingCorruption::BakeCoordinates)
        {
            offset = MESH_OFFSET + sizeof(format::MeshRecord) + sizeof(format::VertexRecord);
            word = 0x40000000U; // Bake U = 2 is outside the normalized chart.
        }
        else if constexpr (Corruption == LightingCorruption::NonfiniteLight)
        {
            offset = LIGHTING_OFFSET + sizeof(format::LightingRecord) + sizeof(uint64) + 2 * sizeof(uint32);
            word = 0x7fc00000U;
        }
        else if constexpr (Corruption == LightingCorruption::EqualCone ||
                           Corruption == LightingCorruption::OuterBoundary)
        {
            offset = LIGHTING_OFFSET + sizeof(format::LightingRecord) + sizeof(format::LightRecord) - sizeof(float32);
            word = Corruption == LightingCorruption::EqualCone ? 0x3f800000U : 0xbf800000U;
        }
        else if constexpr (Corruption == LightingCorruption::InnerBoundary)
        {
            offset =
                LIGHTING_OFFSET + sizeof(format::LightingRecord) + sizeof(format::LightRecord) - 2 * sizeof(float32);
            word = 0xbf800000U;
        }
        else if constexpr (Corruption == LightingCorruption::Dimensions)
        {
            offset = LIGHTING_OFFSET + 3 * sizeof(uint32);
        }
        for (usize byte = 0; byte < sizeof(uint32); ++byte)
        {
            outResult.Bundle[offset + byte] = static_cast<uint8>(word >> (byte * 8));
        }
        return true;
    }
}
} // namespace

TEST_CASE("Malformed v3 source fields never publish a candidate catalog", "[scene_assets][lighting]")
{
    GoldenProject golden;
    const std::string root = golden.Project.string();
    AssetOptions options = golden.Options;
    using FixtureCook = decltype(options.CookOrNull);
    constexpr usize CORRUPTION_CASES = 8;
    constexpr StaticArray<FixtureCook, CORRUPTION_CASES> COOKERS{
        CookCorruptLighting<LightingCorruption::ReservedMaterial>,
        CookCorruptLighting<LightingCorruption::BakeCoordinates>,
        CookCorruptLighting<LightingCorruption::NonfiniteLight>,
        CookCorruptLighting<LightingCorruption::EqualCone>,
        CookCorruptLighting<LightingCorruption::InnerBoundary>,
        CookCorruptLighting<LightingCorruption::OuterBoundary>,
        CookCorruptLighting<LightingCorruption::Dimensions>,
        CookCorruptLighting<LightingCorruption::Truncated>};
    AssetError error;
    Array<uint8> before;
    REQUIRE(ReadCatalog(root, before, error));
    Array<uint8> empty;
    REQUIRE(CreateLevel("Reject", options, empty, error));
    for (const FixtureCook cook : COOKERS)
    {
        options.CookOrNull = cook;
        options.SourceOrigin = "/lighting/corrupt";
        Array<uint8> rejected;
        CHECK_FALSE(ImportScene(root, golden.Source, ToSpan(empty), options, rejected, error));
        CHECK(error.Code == AssetErrorCode::InvalidScene);
        Array<uint8> after;
        REQUIRE(ReadCatalog(root, after, error));
        CHECK(ToText(before) == ToText(after));
    }
}

TEST_CASE("Scene catalog reads admit their byte ceiling and reject overflow without replacing output",
          "[scene_assets][limits]")
{
    const std::filesystem::path work = MakeWorkDirectory();
    std::filesystem::create_directories(work / "assets");
    const std::filesystem::path path = work / "assets/catalog.json";
    constexpr std::string_view EMPTY_CATALOG = "{\"resources\":{},\"version\":1}\n";
    std::string input(EMPTY_CATALOG);
    input.resize(MAX_CATALOG_BYTES, ' ');
    {
        std::ofstream file(path, std::ios::binary);
        file.write(input.data(), static_cast<std::streamsize>(input.size()));
        file.close();
        REQUIRE(file.good() == true);
    }
    Array<uint8> catalog;
    AssetError error;
    REQUIRE(ReadCatalog(work.string(), catalog, error) == true);
    CHECK(ToText(catalog) == EMPTY_CATALOG);
    {
        std::ofstream file(path, std::ios::binary | std::ios::app);
        file.put(' ');
        file.close();
        REQUIRE(file.good() == true);
    }
    CHECK(ReadCatalog(work.string(), catalog, error) == false);
    CHECK(error.Code == AssetErrorCode::AssetCorrupt);
    CHECK(ToText(catalog) == EMPTY_CATALOG);
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

namespace
{
/// Source edits the synthetic cook makes after the reference cook read its copied
/// source, so the import's recheck must see them. Inputs are checked in key order:
/// LICENSE.txt first, then models/, scene-v4.pbrt, textures/Tiles.tga and last
/// textures/wood5.tga.
enum class SourceEdit : uint8
{
    None,
    /// The first input changes and the last is removed: the change is reported.
    ChangeFirstRemoveLast,
    /// The first input is removed and the last changes: the missing file is reported.
    RemoveFirstChangeLast,
    /// A middle input becomes a symlink out of the source and the last changes: the escape is reported.
    EscapeMiddleChangeLast,
    /// The first input changes and a middle one escapes: the change is reported.
    ChangeFirstEscapeMiddle,
};

constexpr std::string_view FIRST_INPUT = "LICENSE.txt";
constexpr std::string_view MIDDLE_INPUT = "textures/Tiles.tga";
constexpr std::string_view LAST_INPUT = "textures/wood5.tga";

SourceEdit sourceEditAfterCook = SourceEdit::None;

void ChangeSource(const std::filesystem::path& source, std::string_view name)
{
    std::ofstream(source / name, std::ios::binary | std::ios::app) << "edited";
}

void RemoveSource(const std::filesystem::path& source, std::string_view name)
{
    std::error_code ignored;
    std::filesystem::remove(source / name, ignored);
}

/// Replace an input with a symlink to work/outside.tga, beside the source directory.
void EscapeSource(const std::filesystem::path& source, std::string_view name)
{
    RemoveSource(source, name);
    std::error_code ignored;
    std::filesystem::create_symlink(source.parent_path() / "outside.tga", source / name, ignored);
}

bool CookThenEditSource(std::string_view source,
                        CookResult& outResult,
                        CookError& outError,
                        const Cancellation* cancelOrNull) noexcept
{
    if (Cook(source, outResult, outError, cancelOrNull) == false)
    {
        return false;
    }
    // Test-only: a failed edit fails the cook rather than escaping the noexcept hook.
    try
    {
        const std::filesystem::path root(source);
        switch (sourceEditAfterCook)
        {
            case SourceEdit::None:
                break;
            case SourceEdit::ChangeFirstRemoveLast:
                ChangeSource(root, FIRST_INPUT);
                RemoveSource(root, LAST_INPUT);
                break;
            case SourceEdit::RemoveFirstChangeLast:
                RemoveSource(root, FIRST_INPUT);
                ChangeSource(root, LAST_INPUT);
                break;
            case SourceEdit::EscapeMiddleChangeLast:
                EscapeSource(root, MIDDLE_INPUT);
                ChangeSource(root, LAST_INPUT);
                break;
            case SourceEdit::ChangeFirstEscapeMiddle:
                ChangeSource(root, FIRST_INPUT);
                EscapeSource(root, MIDDLE_INPUT);
                break;
        }
    }
    catch (...)
    {
        return false;
    }
    return true;
}

/// What an import of an edited source copy produced, with the scratch path replaced by <work>.
struct EditedImport final
{
    bool IsImported = false;
    AssetErrorCode Code = AssetErrorCode::InvalidScene;
    std::string Message;
    std::string Level;
    /// After an unedited import: the commit of a fresh candidate whose source then changed.
    bool IsStaleCommitted = false;
    AssetErrorCode StaleCode = AssetErrorCode::InvalidScene;
    std::string StaleMessage;
};

std::string WithoutWorkPath(std::string_view message, const std::filesystem::path& work)
{
    std::string text(message);
    // The cooker spells resolved paths with '/' separators on every host.
    const std::string prefix = std::filesystem::canonical(work).generic_string();
    const usize at = text.find(prefix);
    if (at != std::string::npos)
    {
        text.replace(at, prefix.size(), "<work>");
    }
    return text;
}

/// Import a fresh copy of the golden source through CookThenEditSource.
EditedImport ImportEditedSource(SourceEdit edit, ludus::foundation::threading::JobSystem* jobsOrNull)
{
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::copy(std::string(GOLDENS) + "/source", source, std::filesystem::copy_options::recursive);
    std::ofstream(work / "outside.tga", std::ios::binary) << "outside";
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.CookOrNull = CookThenEditSource;
    options.JobsOrNull = jobsOrNull;
    AssetError error;
    Array<uint8> empty;
    REQUIRE(CreateLevel("Edited", options, empty, error));
    EditedImport result;
    Array<uint8> level;
    sourceEditAfterCook = edit;
    result.IsImported = ImportScene(project.string(), source.string(), ToSpan(empty), options, level, error);
    sourceEditAfterCook = SourceEdit::None;
    result.Code = error.Code;
    result.Message = WithoutWorkPath(error.Message.View(), work);
    result.Level = ToText(level);
    if (result.IsImported == true)
    {
        // The commit rechecks the source the candidate was prepared from.
        ImportCandidate candidate;
        REQUIRE(PrepareImport(project.string(), source.string(), ToSpan(level), options, candidate, error));
        ChangeSource(source, FIRST_INPUT);
        AssetError stale;
        const content::Digest* publishedOrNull =
            candidate.HasPublishedCatalog == true ? &candidate.PublishedCatalog : nullptr;
        result.IsStaleCommitted = CommitImport(project.string(),
                                               ToSpan(candidate.Level),
                                               ToSpan(candidate.Catalog),
                                               publishedOrNull,
                                               source.string(),
                                               options,
                                               stale);
        result.StaleCode = stale.Code;
        result.StaleMessage = WithoutWorkPath(stale.Message.View(), work);
    }
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
    return result;
}
} // namespace

TEST_CASE("Source input rechecks report the serial result for every worker count", "[scene_assets][jobs]")
{
    struct Expectation
    {
        SourceEdit Edit = SourceEdit::None;
        AssetErrorCode Code = AssetErrorCode::InvalidScene;
        std::string_view Message;
    };
    const Expectation expectations[] = {
        {SourceEdit::None, AssetErrorCode::Conflict, "Source changed before catalog publication"},
        {SourceEdit::ChangeFirstRemoveLast, AssetErrorCode::Conflict, "Source changed during conversion"},
        {SourceEdit::RemoveFirstChangeLast,
         AssetErrorCode::AssetCorrupt,
         "No such file or directory: '<work>/source/LICENSE.txt'"},
        {SourceEdit::EscapeMiddleChangeLast,
         AssetErrorCode::UnsupportedScene,
         "asset symlink escapes source directory"},
        {SourceEdit::ChangeFirstEscapeMiddle, AssetErrorCode::Conflict, "Source changed during conversion"},
    };
    constexpr usize WORKER_BUDGET_COUNT = 3;
    constexpr StaticArray<uint32, WORKER_BUDGET_COUNT> WORKER_BUDGETS{0, 1, 3};
    for (const Expectation& expectation : expectations)
    {
        INFO("edit " << static_cast<int>(expectation.Edit));
        const EditedImport serial = ImportEditedSource(expectation.Edit, nullptr);
        INFO(serial.Message);
        if (expectation.Edit == SourceEdit::None)
        {
            REQUIRE(serial.IsImported == true);
            CHECK(serial.IsStaleCommitted == false);
            CHECK(serial.StaleCode == expectation.Code);
            CHECK(serial.StaleMessage == expectation.Message);
        }
        else
        {
            CHECK(serial.IsImported == false);
            CHECK(serial.Code == expectation.Code);
            CHECK(serial.Message == expectation.Message);
        }
        for (const uint32 workers : WORKER_BUDGETS)
        {
            INFO("workers " << workers);
            ludus::foundation::threading::JobSystem system;
            REQUIRE(system.Initialize({ .WorkerCount = workers }) == ludus::foundation::threading::JobStatus::Ok);
            const EditedImport parallel = ImportEditedSource(expectation.Edit, &system);
            CHECK(parallel.IsImported == serial.IsImported);
            CHECK(parallel.Code == serial.Code);
            CHECK(parallel.Message == serial.Message);
            CHECK(parallel.Level == serial.Level);
            CHECK(parallel.IsStaleCommitted == serial.IsStaleCommitted);
            CHECK(parallel.StaleCode == serial.StaleCode);
            CHECK(parallel.StaleMessage == serial.StaleMessage);
        }
    }
}

TEST_CASE("Source-preserving PBRT materials survive project publication and moved reopen", "[scene_assets][materials]")
{
    namespace format = ludus::content::scene_format;
    GoldenProject project;
    AssetOptions options = project.Options;
    options.ShouldPreserveReferenceMaterials = true; // Exercise the production default route.
    Array<uint8> empty;
    AssetError error;
    REQUIRE(CreateLevel("Materials", options, empty, error) == true);
    Array<uint8> imported;
    REQUIRE(ImportScene(project.Project.string(), project.Source, ToSpan(empty), options, imported, error) == true);
    Array<uint8> bundle;
    REQUIRE(AssembleLevel(project.Project.string(), ToSpan(imported), {}, bundle, error) == true);
    ludus::resources::SceneDefinition scene;
    REQUIRE(ludus::resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), scene) ==
            ludus::resources::Status::Ok);
    bool hasPaint = false;
    bool hasBrass = false;
    bool hasCoating = false;
    usize emitterCount = 0;
    std::map<float32, bool> emissions;
    for (const ludus::resources::SceneMaterial& material : scene.Materials)
    {
        REQUIRE(material.HasSourceMaterial == true);
        CHECK(material.SourceIdentity != 0);
        if (material.Name.View() == "Paint")
        {
            hasPaint = true;
            CHECK(material.Scattering.Model == format::MaterialModel::Diffuse);
            CHECK(material.Reflectance.X == 0.2F);
            CHECK(material.Reflectance.Y == 0.4F);
            CHECK(material.Reflectance.Z == 0.6F);
            CHECK(material.Texture == format::NO_TEXTURE);
        }
        if (material.Name.View() == "Brass")
        {
            hasBrass = true;
            CHECK(material.Scattering.Model == format::MaterialModel::Conductor);
            CHECK(material.Scattering.Eta[0] == 0.444F);
            CHECK(material.Scattering.K[2] == 1.829F);
            CHECK(material.Scattering.AlphaU == 0.1F);
            CHECK(material.Scattering.AlphaV == 0.1F);
        }
        if (material.Name.View() == "Tiles")
        {
            hasCoating = true;
            CHECK(material.Scattering.Model == format::MaterialModel::CoatedDiffuse);
            CHECK(material.Scattering.AlphaU == 0.01F);
        }
        if (material.Emission.X > 0)
        {
            ++emitterCount;
            emissions[material.Emission.X] = true;
            CHECK(material.IsEmissionTwoSided == false);
        }
    }
    REQUIRE(hasPaint == true);
    REQUIRE(hasBrass == true);
    REQUIRE(hasCoating == true);
    CHECK(emitterCount == 4);
    CHECK(emissions.count(10.0F) == 1);
    CHECK(emissions.count(3.0F) == 1);
    CHECK(emissions.count(20.0F) == 1);
    CHECK(emissions.count(0.5F) == 1);
    usize extensionOffset = sizeof(format::Header);
    for (const ludus::resources::SceneTexture& texture : scene.Textures)
    {
        extensionOffset += sizeof(format::TextureRecord) + texture.Pixels.GetSize();
    }
    extensionOffset += sizeof(format::MaterialRecordV6);
    Array<uint8> malformed;
    REQUIRE(malformed.TryAddRange(bundle.AsView()) == true);
    REQUIRE(TryWriteLittleEndian(~uint32{0},
                                 {malformed.GetData() + extensionOffset + offsetof(format::MaterialExtensionV7, Model),
                                  sizeof(uint32)}) == true);
    const usize preservedCount = scene.Materials.GetSize();
    CHECK(ludus::resources::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) !=
          ludus::resources::Status::Ok);
    CHECK(scene.Materials.GetSize() == preservedCount);
    REQUIRE(TryWriteLittleEndian(uint32{0},
                                 {malformed.GetData() + extensionOffset + offsetof(format::MaterialExtensionV7, Model),
                                  sizeof(uint32)}) == true);
    REQUIRE(
        TryWriteLittleEndian(static_cast<uint32>(format::MAX_MATERIAL_NAME_BYTES + 1),
                             {malformed.GetData() + extensionOffset + offsetof(format::MaterialExtensionV7, NameBytes),
                              sizeof(uint32)}) == true);
    CHECK(ludus::resources::SceneDefinition::Decode(malformed.GetData(), malformed.GetSize(), scene) !=
          ludus::resources::Status::Ok);
    CHECK(scene.Materials.GetSize() == preservedCount);
    Array<uint8> saved;
    REQUIRE(SaveLevel(project.Project.string(), "scenes/materials.lulevel", ToSpan(imported), nullptr, saved, error) ==
            true);
    const std::filesystem::path moved = project.Work / "moved-materials";
    std::filesystem::copy(project.Project, moved, std::filesystem::copy_options::recursive);
    Array<uint8> reopened;
    REQUIRE(OpenLevel(moved.string(), "scenes/materials.lulevel", reopened, error) == true);
    Array<uint8> assembled;
    REQUIRE(AssembleLevel(moved.string(), ToSpan(reopened), {}, assembled, error) == true);
    CHECK(ToText(bundle) == ToText(assembled));
    // One truncated extension must not publish a replacement definition.
    const usize oldMaterials = scene.Materials.GetSize();
    CHECK(ludus::resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize() - 1, scene) !=
          ludus::resources::Status::Ok);
    CHECK(scene.Materials.GetSize() == oldMaterials);
}

TEST_CASE("Named material and grouped mesh resources survive reordered PBRT declarations", "[scene_assets][materials]")
{
    GoldenProject project;
    const std::filesystem::path source = project.Work / "reordered-source";
    std::filesystem::copy(project.Source, source, std::filesystem::copy_options::recursive);
    AssetOptions options = project.Options;
    options.ShouldPreserveReferenceMaterials = true;
    Array<uint8> empty;
    Array<uint8> first;
    AssetError error;
    REQUIRE(CreateLevel("Identities", options, empty, error) == true);
    REQUIRE(ImportScene(project.Project.string(), source.string(), ToSpan(empty), options, first, error) == true);
    const auto collect = [&project]() {
        std::map<std::string, std::string> result;
        detail::JsonTree catalog;
        detail::JsonIndex root = detail::NO_JSON_NODE;
        content::MessageText message;
        const std::string bytes = ReadWhole(project.Project / "assets/catalog.json");
        REQUIRE(detail::ParsePythonJson(ToSpan(bytes), catalog, root, message) == true);
        const detail::JsonIndex resources = catalog.GetMember(root, "resources");
        for (usize index = 0; index < catalog.GetCount(resources); ++index)
        {
            const std::string identity(catalog.GetKey(resources, index));
            const detail::JsonIndex record = catalog.GetValue(resources, index);
            if (catalog.IsString(catalog.GetMember(record, "kind"), "mesh") == true)
            {
                result["mesh/" + identity] = std::string(catalog.GetText(catalog.GetMember(record, "sha256")));
            }
            if (catalog.IsString(catalog.GetMember(record, "kind"), "material") == false)
            {
                continue;
            }
            const std::string path(catalog.GetText(catalog.GetMember(record, "path")));
            const std::string materialBytes = ReadWhole(project.Project / path);
            detail::JsonTree material;
            detail::JsonIndex materialRoot = detail::NO_JSON_NODE;
            REQUIRE(detail::ParsePythonJson(ToSpan(materialBytes), material, materialRoot, message) == true);
            const detail::JsonIndex sourceMaterial = material.GetMember(materialRoot, "source_material");
            if (sourceMaterial == detail::NO_JSON_NODE)
            {
                continue;
            }
            const std::string name(material.GetText(material.GetMember(sourceMaterial, "name")));
            if (name.empty() == false)
            {
                result["material/" + name] = identity;
            }
        }
        return result;
    };
    const std::map<std::string, std::string> before = collect();
    REQUIRE(before.empty() == false);
    const std::filesystem::path entry = source / "scene-v4.pbrt";
    std::string text = ReadWhole(entry);
    const usize begin = text.find("MakeNamedMaterial \"Brass\"");
    const usize end = text.find("MakeNamedMaterial \"Paint\"", begin);
    REQUIRE(begin != std::string::npos);
    REQUIRE(end != std::string::npos);
    const std::string brass = text.substr(begin, end - begin);
    text.erase(begin, end - begin);
    const usize destination = text.find("MakeNamedMaterial \"WallPaper\"");
    REQUIRE(destination != std::string::npos);
    text.insert(destination, brass);
    std::ofstream(entry, std::ios::binary) << text;
    Array<uint8> second;
    REQUIRE(ImportScene(project.Project.string(), source.string(), ToSpan(first), options, second, error) == true);
    CHECK(collect() == before);
}

TEST_CASE("Coating parameters round trip and unsupported layer overrides preserve cook outputs",
          "[scene_assets][coating]")
{
    namespace format = ludus::content::scene_format;
    GoldenProject project;
    const std::filesystem::path source = project.Work / "coating-source";
    std::filesystem::copy(project.Source, source, std::filesystem::copy_options::recursive);
    const std::filesystem::path entry = source / "scene-v4.pbrt";
    const std::string original = ReadWhole(entry);
    constexpr std::string_view MARKER = "\"string type\" [ \"coateddiffuse\" ]";
    const usize markerBegin = original.find(MARKER);
    REQUIRE(markerBegin != std::string::npos);
    const usize insertion = markerBegin + MARKER.size();
    std::string text = original;
    text.insert(insertion,
                " \"float eta\" [ 1.33 ] \"float thickness\" [ 0.03 ] \"rgb albedo\" [ 0 0 0 ]"
                " \"float g\" [ 0 ] \"integer maxdepth\" [ 10 ] \"integer nsamples\" [ 1 ] ");
    std::ofstream(entry, std::ios::binary) << text;
    CookResult result;
    CookError error;
    CookResult legacy;
    CHECK(Cook(source.string(), legacy, error) == false);
    CHECK(error.Result == ludus::content::Status::Invalid);
    const bool isCooked = CookMaterials(source.string(), result, error);
    INFO(error.Message.View());
    REQUIRE(isCooked == true);
    ludus::resources::SceneDefinition scene;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), scene) ==
            ludus::resources::Status::Ok);
    bool hasCoating = false;
    for (const ludus::resources::SceneMaterial& material : scene.Materials)
    {
        if (material.Name.View() == "Floor")
        {
            hasCoating = true;
            CHECK(material.Scattering.Model == format::MaterialModel::CoatedDiffuse);
            CHECK(material.Scattering.CoatingEta == 1.33F);
            CHECK(material.Scattering.CoatingThickness == 0.03F);
        }
    }
    REQUIRE(hasCoating == true);
    const std::string preserved = ToText(result.Bundle);
    for (const std::string_view unsupported : {
             " \"rgb albedo\" [ 0.1 0 0 ] ",
             " \"texture albedo\" [ \"Wood\" ] ",
             " \"float eta\" [ 0.5 ] ",
             " \"float thickness\" [ -1 ] ",
             " \"float g\" [ 0.2 ] ",
             " \"integer maxdepth\" [ 2 ] ",
             " \"integer nsamples\" [ 2 ] ",
             " \"spectrum eta\" [ 1.5 ] ",
         })
    {
        CAPTURE(unsupported);
        text = original;
        text.insert(insertion, unsupported);
        std::ofstream(entry, std::ios::binary) << text;
        CHECK(CookMaterials(source.string(), result, error) == false);
        CHECK(error.Result == ludus::content::Status::Invalid);
        CHECK(ToText(result.Bundle) == preserved);
    }
}

TEST_CASE("Typed PBRT cooks isotropic solid glass and rejects rough thin slabs", "[scene_assets][dielectric]")
{
    namespace format = ludus::content::scene_format;
    GoldenProject project;
    const std::filesystem::path source = project.Work / "dielectric-source";
    std::filesystem::copy(project.Source, source, std::filesystem::copy_options::recursive);
    const std::filesystem::path entry = source / "scene-v4.pbrt";
    const std::string original = ReadWhole(entry);
    constexpr std::string_view PAINT = "\"string type\" [ \"diffuse\" ] \"rgb reflectance\" [ 0.2 0.4 0.6 ]";
    const usize paintBegin = original.find(PAINT);
    REQUIRE(paintBegin != std::string::npos);
    const auto replacePaint = [&](std::string_view definition) noexcept -> std::string {
        std::string text = original;
        text.replace(paintBegin, PAINT.size(), definition);
        return text;
    };
    CookResult result;
    CookError error;
    for (const bool isThin : {false, true})
    {
        CAPTURE(isThin);
        std::ofstream(entry, std::ios::binary)
            << replacePaint(isThin == true ? "\"string type\" [ \"thindielectric\" ] \"float eta\" [ 1.33 ]"
                                           : "\"string type\" [ \"dielectric\" ] \"float eta\" [ 1.33 ]"
                                             " \"bool remaproughness\" [ false ] \"float roughness\" [ 0 ]");
        const bool isCooked = CookMaterials(source.string(), result, error);
        INFO(error.Message.View());
        REQUIRE(isCooked == true);
        ludus::resources::SceneDefinition scene;
        REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), scene) ==
                ludus::resources::Status::Ok);
        bool hasGlass = false;
        for (const ludus::resources::SceneMaterial& material : scene.Materials)
        {
            if (material.Name.View() == "Paint")
            {
                hasGlass = true;
                CHECK(material.Scattering.Model ==
                      (isThin == true ? format::MaterialModel::ThinDielectric : format::MaterialModel::Dielectric));
                CHECK(material.Scattering.Eta[0] == 1.33F);
                CHECK(material.Scattering.Eta[2] == 1.33F);
                CHECK(material.Scattering.K[1] == 0);
                CHECK(material.Scattering.AlphaU == format::MIN_MATERIAL_ALPHA);
                CHECK(material.Reflectance.X == format::DIELECTRIC_FALLBACK_REFLECTANCE);
            }
        }
        REQUIRE(hasGlass == true);
    }
    std::ofstream(entry, std::ios::binary)
        << replacePaint("\"string type\" [ \"dielectric\" ] \"float roughness\" [ 0.25 ]");
    REQUIRE(CookMaterials(source.string(), result, error) == true);
    ludus::resources::SceneDefinition roughScene;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), roughScene) ==
            ludus::resources::Status::Ok);
    bool hasRoughGlass = false;
    for (const ludus::resources::SceneMaterial& material : roughScene.Materials)
    {
        if (material.Name.View() == "Paint")
        {
            hasRoughGlass = true;
            CHECK(material.Scattering.AlphaU == 0.5F);
            CHECK(material.Scattering.AlphaV == 0.5F);
        }
    }
    REQUIRE(hasRoughGlass == true);
    // An index spectrum, a pbrt-v4 named glass or (wavelength nm, index) pairs, cooks to its declared n_d and Abbe
    // number through the F, d and C lines (format::DielectricDispersion).
    struct DispersiveCase final
    {
        std::string_view Definition;
        format::DielectricDispersion Expected;
    };
    constexpr float32 ABBE_TOLERANCE = 1e-3F;
    for (const DispersiveCase& dispersive : {
             DispersiveCase{"\"string type\" [ \"thindielectric\" ] \"spectrum eta\" [ \"glass-BK7\" ]",
                            { .IndexD = 1.516803F, .AbbeNumber = 63.99F }},
             // The index falls by 0.0005 per nanometre: n_d = 1.6 + 0.0005 * (600 - 587.5618) and
             // n_F - n_C = 0.0005 * (656.2725 - 486.1327).
             DispersiveCase{"\"string type\" [ \"dielectric\" ] \"spectrum eta\" [ 400 1.7 600 1.6 800 1.5 ]",
                            { .IndexD = 1.6062191F, .AbbeNumber = 0.6062191F / 0.0850699F }},
         })
    {
        CAPTURE(dispersive.Definition);
        std::ofstream(entry, std::ios::binary) << replacePaint(dispersive.Definition);
        const bool isCooked = CookMaterials(source.string(), result, error);
        INFO(error.Message.View());
        REQUIRE(isCooked == true);
        ludus::resources::SceneDefinition scene;
        REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), scene) ==
                ludus::resources::Status::Ok);
        bool hasGlass = false;
        for (const ludus::resources::SceneMaterial& material : scene.Materials)
        {
            if (material.Name.View() == "Paint")
            {
                hasGlass = true;
                const format::DielectricDispersion declared = format::GetDielectricDispersion(material.Scattering);
                CHECK(math::Abs(declared.IndexD - dispersive.Expected.IndexD) <= 1e-6F);
                CHECK(math::Abs(declared.AbbeNumber - dispersive.Expected.AbbeNumber) <= ABBE_TOLERANCE);
                CHECK(material.Scattering.Eta[1] == declared.IndexD);
                CHECK(material.Scattering.K[1] == 0);
                CHECK(material.Scattering.K[2] == 0);
            }
        }
        REQUIRE(hasGlass == true);
    }
    const std::string preserved = ToText(result.Bundle);
    // Reflectance has no dielectric meaning. Anisotropy and rough thin slabs remain unsupported.
    for (const std::string_view unsupported : {
             "\"string type\" [ \"thindielectric\" ] \"float roughness\" [ 0.25 ]",
             "\"string type\" [ \"dielectric\" ] \"bool remaproughness\" [ false ] \"float uroughness\" [ 0.01 ]",
             "\"string type\" [ \"dielectric\" ] \"float eta\" [ 0 ]",
             "\"string type\" [ \"dielectric\" ] \"rgb reflectance\" [ 0.2 0.4 0.6 ]",
             "\"string type\" [ \"thindielectric\" ] \"spectrum eta\" [ \"glass-unknown\" ]",
             "\"string type\" [ \"dielectric\" ] \"float eta\" [ 1.5 ] \"spectrum eta\" [ \"glass-BK7\" ]",
             // The F to C lines lie outside these samples, and an index rising with wavelength is anomalous.
             "\"string type\" [ \"dielectric\" ] \"spectrum eta\" [ 500 1.52 600 1.515 ]",
             "\"string type\" [ \"dielectric\" ] \"spectrum eta\" [ 400 1.5 800 1.6 ]",
             // An Abbe number of about 2.5, below MIN_DIELECTRIC_ABBE_NUMBER.
             "\"string type\" [ \"dielectric\" ] \"spectrum eta\" [ 400 1.9 800 1.3 ]",
         })
    {
        CAPTURE(unsupported);
        std::ofstream(entry, std::ios::binary) << replacePaint(unsupported);
        CHECK(CookMaterials(source.string(), result, error) == false);
        CHECK(error.Result == ludus::content::Status::Invalid);
        CHECK(ToText(result.Bundle) == preserved);
    }
}

TEST_CASE("Typed PBRT cooks named metal spectra into a LUSCN v19 conductor index spectrum",
          "[scene_assets][conductor-spectrum]")
{
    namespace format = ludus::content::scene_format;
    GoldenProject project;
    const std::filesystem::path source = project.Work / "conductor-source";
    std::filesystem::copy(project.Source, source, std::filesystem::copy_options::recursive);
    const std::filesystem::path entry = source / "scene-v4.pbrt";
    const std::string original = ReadWhole(entry);
    constexpr std::string_view PAINT = "\"string type\" [ \"diffuse\" ] \"rgb reflectance\" [ 0.2 0.4 0.6 ]";
    const usize paintBegin = original.find(PAINT);
    REQUIRE(paintBegin != std::string::npos);
    const auto replacePaint = [&](std::string_view definition) noexcept -> std::string {
        std::string text = original;
        text.replace(paintBegin, PAINT.size(), definition);
        return text;
    };
    CookResult result;
    CookError error;
    std::ofstream(entry, std::ios::binary)
        << replacePaint("\"string type\" [ \"conductor\" ] \"spectrum eta\" [ \"metal-Au-eta\" ]"
                        " \"spectrum k\" [ \"metal-Au-k\" ] \"float uroughness\" [ 0.1 ] \"float vroughness\" [ 0.1 ]"
                        " \"bool remaproughness\" false");
    const bool isCooked = CookMaterials(source.string(), result, error);
    INFO(error.Message.View());
    REQUIRE(isCooked == true);
    uint32 version = 0;
    REQUIRE(core::TryReadLittleEndian<uint32>({result.Bundle.GetData() + format::MAGIC.size(), sizeof(uint32)},
                                              version) == true);
    CHECK(version == format::VERSION_19);
    ludus::resources::SceneDefinition scene;
    REQUIRE(ludus::resources::SceneDefinition::Decode(result.Bundle.GetData(), result.Bundle.GetSize(), scene) ==
            ludus::resources::Status::Ok);
    format::MaterialScattering gold;
    format::SetConductorSpectrumRgbIndex(format::ConductorSpectrum::Gold, gold);
    bool hasGold = false;
    for (const ludus::resources::SceneMaterial& material : scene.Materials)
    {
        if (material.Name.View() == "Paint")
        {
            hasGold = true;
            CHECK(material.Scattering.Model == format::MaterialModel::Conductor);
            CHECK(material.Scattering.IndexSpectrum == format::ConductorSpectrum::Gold);
            // RGB transport reads the spectrum's index at the RGB read wavelengths.
            CHECK(material.Scattering.Eta == gold.Eta);
            CHECK(material.Scattering.K == gold.K);
        }
        else if (format::HasRoughConductorLobe(material.Scattering.Model) == true)
        {
            // Every other conductor of a version 19 bundle carries a None record.
            CHECK(material.Scattering.IndexSpectrum == format::ConductorSpectrum::None);
        }
    }
    REQUIRE(hasGold == true);
    const std::string preserved = ToText(result.Bundle);
    for (const std::string_view unsupported : {
             // The two spectra must name the same tabulated metal, and only tabulated metals.
             "\"string type\" [ \"conductor\" ] \"spectrum eta\" [ \"metal-Au-eta\" ] \"spectrum k\" [ \"metal-Cu-k\" "
             "]",
             "\"string type\" [ \"conductor\" ] \"spectrum eta\" [ \"metal-W-eta\" ] \"spectrum k\" [ \"metal-W-k\" ]",
             "\"string type\" [ \"conductor\" ] \"spectrum eta\" [ \"metal-Ag-eta\" ]",
             "\"string type\" [ \"conductor\" ] \"spectrum eta\" [ \"metal-Ag-eta\" ] \"rgb k\" [ 3 3 3 ]",
         })
    {
        CAPTURE(unsupported);
        std::ofstream(entry, std::ios::binary) << replacePaint(unsupported);
        CHECK(CookMaterials(source.string(), result, error) == false);
        CHECK(error.Result == ludus::content::Status::Invalid);
        CHECK(ToText(result.Bundle) == preserved);
    }
}

TEST_CASE("Editor import keeps a conductor index spectrum through the catalog and assembly",
          "[scene_assets][conductor-spectrum]")
{
    namespace format = ludus::content::scene_format;
    const std::filesystem::path work = MakeWorkDirectory();
    const std::filesystem::path project = work / "project";
    const std::filesystem::path source = work / "source";
    std::filesystem::create_directories(project);
    std::filesystem::create_directories(source);
    {
        std::ofstream file(source / "room.luscene.json", std::ios::binary);
        file << R"({"format": "ludus.scene", "version": 1, "name": "Metal room",
            "materials": [{"name": "Copper", "model": "mix", "weight": 1, "base_color": [1, 1, 1],
                           "conductor": {"alpha": 0.1, "index_spectrum": "copper"}},
                          {"name": "Painted", "model": "mix", "weight": 0.5, "base_color": [0.5, 0.5, 0.5],
                           "conductor": {"alpha": 0.2, "eta": [1, 1, 1], "k": [2, 2, 2]}}],
            "objects": [{"name": "Block", "material": "Copper", "positions": [[0, 0, 0], [1, 0, 0], [0, 1, 0]],
                         "polygons": [[0, 1, 2]]},
                        {"name": "Wall", "material": "Painted", "positions": [[0, 0, 1], [1, 0, 1], [0, 1, 1]],
                         "polygons": [[0, 1, 2]]}]})";
    }
    SequentialUuids counter;
    UuidSource uuids{&SequentialUuids::Generate, &counter};
    AssetOptions options;
    options.UuidsOrNull = &uuids;
    options.SourceOrigin = VIRTUAL_ORIGIN;
    options.SourceEntry = "room.luscene.json";
    AssetError error;
    Array<uint8> level;
    REQUIRE(CreateLevel("Imported", options, level, error));
    const std::string root = project.string();
    const std::string sourceText = source.string();
    EditorSceneRequest request;
    request.Root = root;
    request.Source = sourceText;
    request.Level = ToSpan(level);
    request.Operation = EditorSceneOperation::Import;
    EditorSceneResult imported;
    const bool isImported = OperateEditorScene(request, options, imported, error);
    INFO(Describe(error));
    REQUIRE(isImported == true);
    const std::string candidate = GetResponseMember(imported.Response, "level");
    request.Operation = EditorSceneOperation::CommitImport;
    request.Level = ToSpan(candidate);
    request.Catalog = ToSpan(imported.Catalog);
    EditorSceneResult committed;
    REQUIRE(OperateEditorScene(request, options, committed, error) == true);
    // Assembly reads the spectrum back from the committed material description.
    request.Operation = EditorSceneOperation::Assemble;
    request.Catalog = {};
    EditorSceneResult assembled;
    REQUIRE(OperateEditorScene(request, options, assembled, error) == true);
    uint32 version = 0;
    REQUIRE(core::TryReadLittleEndian<uint32>({assembled.Scene.GetData() + format::MAGIC.size(), sizeof(uint32)},
                                              version) == true);
    CHECK(version == format::VERSION_19);
    ludus::resources::SceneDefinition decoded;
    REQUIRE(ludus::resources::SceneDefinition::Decode(assembled.Scene.GetData(), assembled.Scene.GetSize(), decoded) ==
            ludus::resources::Status::Ok);
    REQUIRE(decoded.Materials.GetSize() == 2);
    bool hasCopper = false;
    bool hasPainted = false;
    for (const ludus::resources::SceneMaterial& material : decoded.Materials)
    {
        CHECK(material.Scattering.Model == format::MaterialModel::DiffuseConductorMix);
        if (material.Name.View() == "Copper")
        {
            hasCopper = true;
            CHECK(material.Scattering.IndexSpectrum == format::ConductorSpectrum::Copper);
        }
        if (material.Name.View() == "Painted")
        {
            hasPainted = true;
            CHECK(material.Scattering.IndexSpectrum == format::ConductorSpectrum::None);
        }
    }
    CHECK(hasCopper == true);
    CHECK(hasPainted == true);
    std::error_code ignored;
    std::filesystem::remove_all(work, ignored);
}

TEST_CASE("World eye overrides create a LUSCN v16 variant and validate the iris extent", "[scene_assets][eye]")
{
    namespace format = ludus::content::scene_format;
    namespace resources = ludus::resources;
    GoldenProject golden;
    std::string level = ToText(golden.Level);
    const usize slot = level.find(R"("transform":[)");
    REQUIRE(slot != std::string::npos);
    level.insert(
        slot,
        R"("eye":{"cornea_index":1,"iris_radius":0.43,"limbus_radius":0.95,"iris_depth":0.24,"wetness":0.8},)");
    AssetError error;
    Array<uint8> bundle;
    REQUIRE(ValidateLevel(ToSpan(level), error) == true);
    REQUIRE(AssembleLevel(golden.Project.string(), ToSpan(level), {}, bundle, error) == true);
    uint32 version = 0;
    REQUIRE(
        ludus::foundation::core::TryReadLittleEndian<uint32>({bundle.GetData() + format::MAGIC.size(), sizeof(uint32)},
                                                             version) == true);
    CHECK(version == format::VERSION_16);
    resources::SceneDefinition scene;
    REQUIRE(resources::SceneDefinition::Decode(bundle.GetData(), bundle.GetSize(), scene) == resources::Status::Ok);
    usize eyes = 0;
    for (const resources::SceneMaterial& material : scene.Materials)
    {
        if (material.Scattering.Model == format::MaterialModel::Eye)
        {
            ++eyes;
            CHECK(material.Metallic == 0);
            CHECK(format::GetEyeParameters(material.Scattering) == format::EyeParameters{1, 0.43F, 0.95F, 0.24F, 0.8F});
        }
    }
    CHECK(eyes == 1);
    constexpr std::string_view VALID_LIMBUS = R"("limbus_radius":0.95)";
    const usize limbus = level.find(VALID_LIMBUS);
    REQUIRE(limbus != std::string::npos);
    level.replace(limbus, VALID_LIMBUS.size(), R"("limbus_radius":0.42)");
    CHECK(ValidateLevel(ToSpan(level), error) == false);
    CHECK(error.Message.View().find("limbus at least 0.01 globe radii beyond the iris") != std::string_view::npos);
}
