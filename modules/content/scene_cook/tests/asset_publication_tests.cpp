// Asset closures and recoverable publications between project stores (asset_publication.h).

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/asset_publication.h>
#include <ludus/content/scene_cook/scene_assets.h>

#include "scratch_directory.h"

#include <catch2/catch_test_macros.hpp>

#include <span>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::content::scene_cook;
namespace content = ludus::content;
namespace test_support = ludus::test_support;
using ludus::scene_cook_tests::JoinPath;
using ludus::scene_cook_tests::MakeScratchDirectory;

std::span<const uint8> ToSpan(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

std::string ReadText(const std::string& path)
{
    String text;
    INFO(path);
    REQUIRE(test_support::ReadFile(path, text) == true);
    return std::string(text.GetView());
}

void WriteText(const std::string& path, std::string_view text)
{
    REQUIRE(test_support::WriteFile(path, ToSpan(text)) == true);
}

content::Digest HashText(std::string_view text)
{
    content::Hasher hasher;
    REQUIRE(hasher.Add(ToSpan(text)) == true);
    return hasher.Finish();
}

void GenerateSequentialUuid(void* context, uint8 (&outBytes)[16]) noexcept
{
    uint8& next = *static_cast<uint8*>(context);
    for (uint8& byte : outBytes)
    {
        byte = 0;
    }
    ++next;
    outBytes[15] = next;
}

BorrowedView<const uint8> ToBytes(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

/// A store with the golden scene imported, beside an empty project.
class Stores final
{
public:
    Stores()
    {
        mRoot = MakeScratchDirectory("ludus-asset-publication");
        REQUIRE(test_support::CreateDirectories(GetStore()) == true);
        REQUIRE(test_support::CreateDirectories(GetProject()) == true);
        uint8 seed = 0;
        const UuidSource uuids{ .Generate = GenerateSequentialUuid, .ContextOrNull = &seed };
        AssetOptions options{};
        options.UuidsOrNull = &uuids;
        options.ShouldPreserveReferenceMaterials = false;
        AssetError error;
        Array<uint8> level;
        Array<uint8> imported;
        REQUIRE(CreateLevel("Store", options, level, error) == true);
        const bool isImported = ImportScene(GetStore(),
                                            std::string(LUDUS_SCENE_GOLDENS_DIR) + "/source",
                                            {level.GetData(), level.GetSize()},
                                            options,
                                            imported,
                                            error);
        INFO(error.Message.View());
        REQUIRE(isImported == true);
        const std::string catalog = ReadText(JoinPath(GetStore(), "assets/catalog.json"));
        const std::string::size_type begin = catalog.find("material/");
        REQUIRE(begin != std::string::npos);
        REQUIRE(mMaterial.Set(catalog.substr(begin, catalog.find('"', begin) - begin)) == true);
    }
    Stores(const Stores&) = delete;
    Stores& operator=(const Stores&) = delete;
    ~Stores()
    {
        static_cast<void>(test_support::RemoveTree(mRoot));
    }

    [[nodiscard]] std::string GetStore() const
    {
        return JoinPath(mRoot, "store");
    }
    [[nodiscard]] std::string GetProject() const
    {
        return JoinPath(mRoot, "project");
    }
    [[nodiscard]] const content::ResourceId& GetMaterial() const
    {
        return mMaterial;
    }
    [[nodiscard]] Array<AssetClosureRecord> ReadMaterialClosure(const std::string& root) const
    {
        Array<AssetClosureRecord> records;
        AssetError error;
        const bool isRead = ReadAssetClosure(root, {&mMaterial, 1}, records, error);
        INFO(error.Message.View());
        REQUIRE(isRead == true);
        return records;
    }

private:
    std::string mRoot;
    content::ResourceId mMaterial{};
};
} // namespace

TEST_CASE("A resource closure is verified before it is copied", "[asset_publication]")
{
    const Stores stores;
    const std::string objects = JoinPath(stores.GetStore(), "assets/objects");
    const Array<AssetClosureRecord> records = stores.ReadMaterialClosure(stores.GetStore());
    REQUIRE(records.IsEmpty() == false);

    Array<AssetClosureRecord> rejected;
    AssetError error;
    content::ResourceId absent{};
    REQUIRE(absent.Set("material/absent") == true);
    CHECK(ReadAssetClosure(stores.GetStore(), {&absent, 1}, rejected, error) == false);
    CHECK(error.Message.View().find("material/absent") != std::string_view::npos);
    CHECK(rejected.IsEmpty() == true);

    REQUIRE(test_support::RemoveTree(objects) == true);
    CHECK(ReadAssetClosure(stores.GetStore(), {&stores.GetMaterial(), 1}, rejected, error) == false);
    CHECK(error.Code == AssetErrorCode::AssetCorrupt);
}

TEST_CASE("A publication installs assets, documents and its directory together", "[asset_publication]")
{
    const Stores stores;
    const std::string project = stores.GetProject();
    const Array<AssetClosureRecord> records = stores.ReadMaterialClosure(stores.GetStore());
    const std::string store = stores.GetStore();
    const AssetStoreSource source{ .Root = store, .Records = records.AsView() };
    const PublicationFile file{ .Path = "nested/lock.json", .Bytes = ToBytes("first") };
    const PublicationDocument document{ .Path = "selection.json", .Bytes = ToBytes("one") };
    AssetPublication publication{};
    publication.Sources = {&source, 1};
    publication.Documents = {&document, 1};
    publication.Directory = "generated";
    publication.Files = {&file, 1};
    AssetError error;

    // Checking writes nothing.
    REQUIRE(CheckAssetPublication(project, publication, error) == true);
    CHECK(test_support::IsExistingPath(JoinPath(project, "assets/catalog.json")) == false);
    CHECK(test_support::IsExistingPath(JoinPath(project, "selection.json")) == false);

    const bool isPublished = PublishAssets(project, publication, {}, error);
    INFO(error.Message.View());
    REQUIRE(isPublished == true);
    CHECK(ReadText(JoinPath(project, "generated/nested/lock.json")) == "first");
    CHECK(ReadText(JoinPath(project, "selection.json")) == "one");
    CHECK(stores.ReadMaterialClosure(project).GetSize() == records.GetSize());

    // The next publication must name what it replaces.
    CHECK(PublishAssets(project, publication, {}, error) == false);
    CHECK(error.Code == AssetErrorCode::Conflict);
    CHECK(ReadText(JoinPath(project, "generated/nested/lock.json")) == "first");

    const PublicationFile replacement{ .Path = "lock.json", .Bytes = ToBytes("second") };
    PublicationDocument removal{};
    removal.Path = "selection.json";
    removal.HasExpected = true;
    removal.ShouldRemove = true;
    removal.ExpectedDigest = HashText("one");
    publication.Documents = {&removal, 1};
    publication.Files = {&replacement, 1};
    publication.ExpectedFileCount = 1;
    REQUIRE(PublishAssets(project, publication, {}, error) == true);
    CHECK(ReadText(JoinPath(project, "generated/lock.json")) == "second");
    CHECK(test_support::IsExistingPath(JoinPath(project, "generated/nested")) == false);
    CHECK(test_support::IsExistingPath(JoinPath(project, "selection.json")) == false);
}

TEST_CASE("A publication rejects project changes it did not expect", "[asset_publication]")
{
    const Stores stores;
    const std::string project = stores.GetProject();
    const PublicationFile file{ .Path = "lock.json", .Bytes = ToBytes("first") };
    AssetPublication publication{};
    publication.Directory = "generated";
    publication.Files = {&file, 1};
    AssetError error;
    SECTION("document edited since it was read")
    {
        WriteText(JoinPath(project, "selection.json"), "edited");
        PublicationDocument document{ .Path = "selection.json", .Bytes = ToBytes("two"), .HasExpected = true };
        document.ExpectedDigest = HashText("one");
        publication.Documents = {&document, 1};
        CHECK(PublishAssets(project, publication, {}, error) == false);
        CHECK(error.Message.View().find("selection.json") != std::string_view::npos);
        CHECK(ReadText(JoinPath(project, "selection.json")) == "edited");
    }
    SECTION("extra file in the generated directory")
    {
        WriteText(JoinPath(project, "generated/notes.txt"), "mine");
        CHECK(PublishAssets(project, publication, {}, error) == false);
        CHECK(ReadText(JoinPath(project, "generated/notes.txt")) == "mine");
    }
    CHECK(error.Code == AssetErrorCode::Conflict);
    CHECK(test_support::IsExistingPath(JoinPath(project, "generated/lock.json")) == false);
}

TEST_CASE("Publication paths stay inside the project", "[asset_publication]")
{
    const Stores stores;
    AssetError error;
    for (const std::string_view path : {"../escape", "/absolute", ""})
    {
        const PublicationFile file{ .Path = path, .Bytes = ToBytes("x") };
        AssetPublication publication{};
        publication.Directory = "generated";
        publication.Files = {&file, 1};
        INFO(path);
        CHECK(PublishAssets(stores.GetProject(), publication, {}, error) == false);
    }
    CHECK(test_support::IsExistingPath(JoinPath(stores.GetProject(), "generated")) == false);
}
