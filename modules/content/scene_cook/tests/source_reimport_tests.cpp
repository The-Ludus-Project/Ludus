// glTF node metadata and reimport matching
// (docs/development/best-effort-scene-import.md#declare-world-components-in-the-source): authored components, source
// identity across revisions, and the plan that the Editor previews and applies.

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/foundation/containers/span_compatibility.hpp>

#include "import_test_support.h"
#include "python_json.h"

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <map>
#include <span>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::content::scene_cook;
using namespace ludus::scene_import_tests;
using ludus::foundation::core::Array;
using ludus::foundation::core::uint32;
using ludus::foundation::core::uint64;
using ludus::foundation::core::uint8;
using ludus::foundation::core::usize;
namespace detail = ludus::content::scene_cook::detail;

/// One mesh node of a generated source.
struct SourceNode final
{
    std::string Name;
    /// Index into the generated materials: 0 Stone, 1 Brass (textured), 2 Tile (textured).
    uint32 Material = 0;
    /// Members of `extras`, or empty for none.
    std::string Extras;
};

/// Each node places one triangle, `index` metres along +X.
std::string MakeSource(std::span<const SourceNode> nodes, std::string_view extraMembers = {})
{
    // Unused materials are left out, as Blender's exporter does.
    static constexpr std::string_view MATERIALS[] = {
        R"({"name":"Stone"})",
        R"({"name":"Brass","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})",
        R"({"name":"Tile","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})"};
    static constexpr std::string_view IMAGES[] = {
        "",
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGM4YaMBAAL8AS3/gzpXAAAAAElFTkSuQmCC",
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGPQsDkBAAG8AS2dTWR6AAAAAElFTkSuQmCC"};
    std::map<uint32, usize> meshOfMaterial;
    std::string materials;
    std::string meshes;
    std::string textures;
    std::string images;
    usize imageCount = 0;
    std::string nodeText;
    std::string roots;
    for (usize i = 0; i < nodes.size(); ++i)
    {
        const SourceNode& node = nodes[i];
        if (meshOfMaterial.contains(node.Material) == false)
        {
            const usize slot = meshOfMaterial.size();
            meshOfMaterial.emplace(node.Material, slot);
            std::string material(MATERIALS[node.Material]);
            if (IMAGES[node.Material].empty() == false)
            {
                const std::string from = "\"index\":0";
                material.replace(material.find(from), from.size(), "\"index\":" + std::to_string(imageCount));
                textures +=
                    (imageCount == 0 ? "" : ",") + std::string("{\"source\":") + std::to_string(imageCount) + "}";
                images += (imageCount == 0 ? "" : ",") + std::string("{\"uri\":\"data:image/png;base64,") +
                          std::string(IMAGES[node.Material]) + "\"}";
                ++imageCount;
            }
            materials += (slot == 0 ? "" : ",") + material;
            meshes += (slot == 0 ? "" : ",") +
                      std::string(R"({"primitives":[{"attributes":{"POSITION":0},"material":)") + std::to_string(slot) +
                      "}]}";
        }
        const std::string separator = i == 0 ? "" : ",";
        roots += separator + std::to_string(i);
        nodeText += separator + "{\"mesh\":" + std::to_string(meshOfMaterial.at(node.Material)) + ",\"translation\":[" +
                    std::to_string(i * 2) + ",0,0]";
        nodeText += node.Name.empty() == true ? "" : ",\"name\":\"" + node.Name + "\"";
        nodeText += node.Extras.empty() == true ? "" : ",\"extras\":{" + node.Extras + "}";
        nodeText += '}';
    }
    std::string text = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[)" + roots + R"(]}],"nodes":[)" +
                       nodeText + R"(],"meshes":[)" + meshes + R"(],"materials":[)" + materials + "]";
    if (imageCount != 0)
    {
        text += R"(,"textures":[)" + textures + R"(],"images":[)" + images + "]";
    }
    return text +
           R"(,"buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,)"
           R"(AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAAAAAIC/"}],"bufferViews":[{"buffer":0,"byteLength":36}],)"
           R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}])" +
           std::string(extraMembers) + "}";
}

std::string MakeSource(std::initializer_list<SourceNode> nodes, std::string_view extraMembers = {})
{
    return MakeSource(std::span<const SourceNode>(nodes.begin(), nodes.size()), extraMembers);
}

/// A parsed JSON response, level or report.
struct Json final
{
    detail::JsonTree Tree;
    detail::JsonIndex Root = detail::NO_JSON_NODE;

    explicit Json(std::string_view text)
    {
        ludus::content::MessageText message;
        REQUIRE(detail::ParsePythonJson(AsBytes(text), Tree, Root, message) == true);
    }
    [[nodiscard]] std::string Write(detail::JsonIndex node) const
    {
        Array<uint8> bytes;
        REQUIRE(detail::WriteCanonicalJson(Tree, node, bytes) == true);
        std::string text(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize());
        text.pop_back();
        return text;
    }
    [[nodiscard]] std::string Text(detail::JsonIndex node, std::string_view key) const
    {
        const detail::JsonIndex value = Tree.GetMember(node, key);
        REQUIRE(value != detail::NO_JSON_NODE);
        return Tree.GetKind(value) == detail::JsonKind::String ? std::string(Tree.GetText(value)) : Write(value);
    }
    /// Item of the array member whose `field` equals value; NO_JSON_NODE when absent.
    [[nodiscard]] detail::JsonIndex
    Find(detail::JsonIndex array, std::string_view field, std::string_view value) const // NOLINT
    {
        for (usize i = 0; i < Tree.GetCount(array); ++i)
        {
            const detail::JsonIndex item = Tree.GetItem(array, i);
            if (Tree.IsString(Tree.GetMember(item, field), value) == true)
            {
                return item;
            }
        }
        return detail::NO_JSON_NODE;
    }
};

std::string ToText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}

struct SequentialUuids final
{
    uint64 Next = 0;
    static void Generate(void* context, uint8 (&outBytes)[16]) noexcept
    {
        const uint64 value = ++static_cast<SequentialUuids*>(context)->Next;
        for (usize i = 0; i < 16; ++i)
        {
            outBytes[i] = i < 8 ? 0 : static_cast<uint8>(value >> ((15 - i) * 8));
        }
    }
};

/// A project whose level follows a changing glTF source through the Editor operations.
class ReimportProject final
{
public:
    ReimportProject()
    {
        CreateDirectories(JoinPath(mWork, "project"));
        mOptions.UuidsOrNull = &mUuids;
        mOptions.SourceEntry = "scene.gltf";
        AssetError error;
        Array<uint8> created;
        REQUIRE(CreateLevel("Reimport", mOptions, created, error) == true);
        Level = ToText(created);
    }

    void Write(std::initializer_list<SourceNode> nodes)
    {
        WriteFile(JoinPath(mWork, "source/scene.gltf"), MakeSource(nodes));
    }

    /// Preview, import and commit the source; the preview must describe what the import then does.
    void Import(std::string_view hidden = {})
    {
        const std::string root = JoinPath(mWork, "project");
        const std::string source = JoinPath(mWork, "source");
        EditorSceneRequest request;
        request.Root = root;
        request.Source = source;
        request.Level = AsBytes(Level);
        request.HiddenObjects = ludus::foundation::MakeBorrowedView(AsBytes(hidden));
        request.Operation = EditorSceneOperation::PreviewImport;
        EditorSceneResult result;
        AssetError error;
        const bool isPreviewed = OperateEditorScene(request, mOptions, result, error);
        INFO(error.Message.View());
        REQUIRE(isPreviewed == true);
        const Json preview(ToText(result.Response));
        Preview = preview.Text(preview.Root, "import_plan");

        const bool isFirst = Level.find("\"imports\":[]") != std::string::npos;
        request.Operation = EditorSceneOperation::Import;
        const bool isImported = OperateEditorScene(request, mOptions, result, error);
        INFO(error.Message.View());
        REQUIRE(isImported == true);
        const Json response(ToText(result.Response));
        Plan = response.Text(response.Root, "import_plan");
        Level = response.Text(response.Root, "level");
        if (isFirst == false)
        {
            checkPreviewMatchesPlan();
        }

        const std::string catalog = ToText(result.Catalog);
        const detail::JsonIndex expected = response.Tree.GetMember(response.Root, "catalog_expected");
        const std::string digest = response.Text(response.Root, "catalog_expected");
        request.Operation = EditorSceneOperation::CommitImport;
        request.Level = AsBytes(Level);
        request.Catalog = AsBytes(catalog);
        request.HasExpected = response.Tree.GetKind(expected) == detail::JsonKind::String;
        request.Expected = digest;
        const bool isCommitted = OperateEditorScene(request, mOptions, result, error);
        INFO(error.Message.View());
        REQUIRE(isCommitted == true);
    }

    /// Replace one text in the level, as a World edit would.
    void Edit(std::string_view from, std::string_view to)
    {
        const usize at = Level.find(from);
        REQUIRE(at != std::string::npos);
        Level.replace(at, from.size(), to);
    }

    /// Level object named name; an empty text when there is none.
    [[nodiscard]] std::string Object(std::string_view name) const
    {
        const Json level(Level);
        const detail::JsonIndex item = level.Find(level.Tree.GetMember(level.Root, "objects"), "name", name);
        return item == detail::NO_JSON_NODE ? std::string() : level.Write(item);
    }
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the entity, then the member read from it.
    [[nodiscard]] std::string Member(std::string_view name, std::string_view member) const
    {
        const Json object(Object(name));
        return object.Text(object.Root, member);
    }
    [[nodiscard]] usize CountObjects() const
    {
        const Json level(Level);
        return level.Tree.GetCount(level.Tree.GetMember(level.Root, "objects"));
    }
    /// Member of the last plan's entry for entity name; "" when the plan has no such entity.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the entity, then the member read from its entry.
    [[nodiscard]] std::string Planned(std::string_view name, std::string_view member) const
    {
        const Json plan(Plan);
        const detail::JsonIndex item = plan.Find(plan.Tree.GetMember(plan.Root, "entities"), "name", name);
        return item == detail::NO_JSON_NODE ? std::string() : plan.Text(item, member);
    }

    std::string Level;
    std::string Preview;
    std::string Plan;

private:
    /// Only additions differ: they have an ID once imported.
    void checkPreviewMatchesPlan() const
    {
        const Json preview(Preview);
        const Json plan(Plan);
        const detail::JsonIndex previewed = preview.Tree.GetMember(preview.Root, "entities");
        const detail::JsonIndex planned = plan.Tree.GetMember(plan.Root, "entities");
        REQUIRE(preview.Tree.GetCount(previewed) == plan.Tree.GetCount(planned));
        for (usize i = 0; i < plan.Tree.GetCount(planned); ++i)
        {
            const detail::JsonIndex left = preview.Tree.GetItem(previewed, i);
            const detail::JsonIndex right = plan.Tree.GetItem(planned, i);
            const bool isAddition = plan.Text(right, "action") == "add";
            CHECK((preview.Tree.GetMember(left, "id") == detail::NO_JSON_NODE) == isAddition);
            for (usize m = 0; m < plan.Tree.GetCount(right); ++m)
            {
                const std::string_view key = plan.Tree.GetKey(right, m);
                INFO(key);
                if (key != "id" || isAddition == false)
                {
                    CHECK(preview.Text(left, key) == plan.Text(right, key));
                }
            }
        }
    }

    std::string mWork = ludus::scene_cook_tests::MakeScratchDirectory("ludus-source-reimport");
    SequentialUuids mCounter;
    UuidSource mUuids{&SequentialUuids::Generate, &mCounter};
    AssetOptions mOptions;
};

/// Dry-run report of source text.
std::string PreviewReport(std::string_view source, BestEffortResult& outResult)
{
    const std::string work = ludus::scene_cook_tests::MakeScratchDirectory("ludus-node-metadata");
    const std::string entry = JoinPath(work, "scene.gltf");
    WriteFile(entry, source);
    BestEffortOptions options;
    options.IsDryRun = true;
    CookError error;
    const bool isPlanned = ImportGltfBestEffort(entry, options, outResult, error);
    INFO(error.Message.View());
    REQUIRE(isPlanned == true);
    return ToText(outResult.Report);
}

constexpr std::string_view STATIC_COLLIDER = R"("ludus_static_collider":true)";
constexpr uint32 STATIC_COLLIDER_BIT = static_cast<uint32>(SourceComponent::StaticCollider);
constexpr uint32 ALWAYS_LOADED_BIT = static_cast<uint32>(SourceComponent::AlwaysLoaded);
} // namespace

TEST_CASE("A glTF reimport follows source nodes through renames, removals and additions",
          "[scene_assets][gltf][reimport]")
{
    ReimportProject project;
    project.Write({{"Walls", 0, ""},
                   {"Floor", 0, std::string(STATIC_COLLIDER)},
                   {"Lamp", 1, R"("ludus_always_loaded":1)"},
                   {"Trim", 0, ""}});
    project.Import();
    // Walls and Trim have no properties, so they stay merged by material.
    REQUIRE(project.CountObjects() == 3);
    const std::string floorId = project.Member("Floor", "id");
    const std::string lamp = project.Object("Lamp");
    const std::string stoneId = project.Member("Stone", "id");
    CHECK(project.Planned("Floor", "action") == "add");
    CHECK(project.Planned("Floor", "declared") == R"(["static_collider"])");
    CHECK(project.Planned("Lamp", "declared") == R"(["always_loaded"])");
    CHECK(project.Planned("Stone", "declared") == "[]");
    CHECK(project.Member("Floor", "source_node").find(R"("key":"node:Floor")") != std::string::npos);
    CHECK(project.Member("Stone", "source_node").find(R"("key":"material:Stone")") != std::string::npos);

    // World edits: rename the floor and move it.
    const std::string before = project.Object("Floor");
    std::string after = before;
    const std::string_view name = "\"Floor\"";
    after.replace(after.find(name), name.size(), "\"Dance floor\"");
    const std::string_view placed = R"("transform":[1.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,1.0,0.0,)";
    REQUIRE(after.find(placed) != std::string::npos);
    after.replace(after.find(placed), placed.size(), R"("transform":[1.0,0.0,0.0,0.0,1.0,0.0,0.0,0.0,1.0,7.5,)");
    project.Edit(before, after);

    // The next revision drops the lamp with its material and texture, and adds a ramp with another texture.
    project.Write({{"Ramp", 2, std::string(STATIC_COLLIDER)},
                   {"Walls", 0, ""},
                   {"Floor", 0, std::string(STATIC_COLLIDER)},
                   {"Trim", 0, ""}});
    project.Import();
    REQUIRE(project.CountObjects() == 4);
    CHECK(project.Member("Dance floor", "id") == floorId);
    CHECK(project.Member("Dance floor", "transform").find("7.5") != std::string::npos);
    CHECK(project.Member("Dance floor", "source_node").find(R"("key":"node:Floor")") != std::string::npos);
    CHECK(project.Member("Stone", "id") == stoneId);
    CHECK(project.Object("Lamp") == lamp);
    CHECK(project.Planned("Dance floor", "action") == "update");
    CHECK(project.Planned("Dance floor", "previous") == R"(["static_collider"])");
    CHECK(project.Planned("Lamp", "action") == "missing");
    CHECK(project.Planned("Lamp", "previous") == R"(["always_loaded"])");
    CHECK(project.Planned("Ramp", "action") == "add");
    CHECK(project.Object("Floor").empty() == true);

    // The kept lamp still renders after further revisions replace every index-based texture.
    project.Write({{"Ramp", 2, ""}, {"Walls", 0, ""}});
    project.Import();
    CHECK(project.CountObjects() == 4);
    CHECK(project.Object("Lamp") == lamp);
    // The ramp lost its last property but keeps the entity that already stands for it.
    CHECK(project.Planned("Ramp", "action") == "update");
    CHECK(project.Planned("Ramp", "declared") == "[]");
    CHECK(project.Planned("Ramp", "previous") == R"(["static_collider"])");
    CHECK(project.Planned("Dance floor", "action") == "missing");
}

TEST_CASE("Reimport identity survives ludus_id, split groups and entities of older imports",
          "[scene_assets][gltf][reimport]")
{
    ReimportProject project;
    project.Write({{"Floor", 0, ""}, {"Lamp", 1, ""}});
    project.Import();
    REQUIRE(project.CountObjects() == 2);
    const std::string stoneId = project.Member("Stone", "id");
    const std::string brassId = project.Member("Brass", "id");

    // An entity imported before source records existed is recognised by its material.
    for (const std::string_view name : {"Stone", "Brass"})
    {
        const std::string object = project.Object(name);
        const std::string record = ",\"source_node\":" + project.Member(name, "source_node");
        std::string legacy = object;
        REQUIRE(legacy.find(record) != std::string::npos);
        legacy.erase(legacy.find(record), record.size());
        project.Edit(object, legacy);
    }

    // Every Stone node now has its own object: the merged entity continues as the first of them.
    project.Write(
        {{"Floor", 0, std::string(STATIC_COLLIDER)}, {"Step", 0, std::string(STATIC_COLLIDER)}, {"Lamp", 1, ""}});
    project.Import();
    REQUIRE(project.CountObjects() == 3);
    CHECK(project.Member("Stone", "id") == stoneId);
    CHECK(project.Member("Stone", "source_node").find(R"("key":"node:Floor")") != std::string::npos);
    CHECK(project.Planned("Step", "action") == "add");
    CHECK(project.Member("Brass", "id") == brassId);

    // Giving a node a ludus_id keeps its entity, and the ID then survives a rename in the source.
    project.Write({{"Floor", 0, R"("ludus_static_collider":true,"ludus_id":"main-floor")"},
                   {"Step", 0, std::string(STATIC_COLLIDER)},
                   {"Lamp", 1, ""}});
    project.Import();
    CHECK(project.CountObjects() == 3);
    CHECK(project.Member("Stone", "id") == stoneId);
    CHECK(project.Member("Stone", "source_node").find(R"("key":"id:main-floor")") != std::string::npos);
    project.Write({{"Ground", 0, R"("ludus_static_collider":true,"ludus_id":"main-floor")"},
                   {"Stair", 0, std::string(STATIC_COLLIDER)},
                   {"Lamp", 1, ""}});
    project.Import();
    CHECK(project.Member("Stone", "id") == stoneId);
    CHECK(project.Planned("Stone", "action") == "update");
    // Without an ID, a source rename is a removal and an addition.
    CHECK(project.Planned("Step", "action") == "missing");
    CHECK(project.Planned("Stair", "action") == "add");
    CHECK(project.CountObjects() == 4);
    // A node with an ID that takes a removed node's name does not take over its entity.
    project.Write({{"Stair", 0, R"("ludus_static_collider":true,"ludus_id":"main-floor")"}, {"Lamp", 1, ""}});
    project.Import();
    CHECK(project.Planned("Stone", "action") == "update");
    CHECK(project.Planned("Stair", "action") == "missing");
    CHECK(project.CountObjects() == 4);
}

TEST_CASE("A glTF reimport refreshes hidden and duplicated entities without adding copies",
          "[scene_assets][gltf][reimport]")
{
    ReimportProject project;
    project.Write({{"Floor", 0, std::string(STATIC_COLLIDER)}, {"Walls", 1, ""}});
    project.Import();
    const std::string floor = project.Object("Floor");
    const std::string walls = project.Object("Brass");

    // The Editor leaves hidden instances out of the level and sends them separately.
    const usize at = project.Level.find(floor);
    const bool isFirst = project.Level[at - 1] == '[';
    project.Edit(isFirst == true ? floor + "," : "," + floor, "");
    std::string copy = walls;
    copy.replace(copy.find("\"id\":\"") + 6, 8, "ffffffff");
    project.Edit(walls, walls + "," + copy);
    REQUIRE(project.CountObjects() == 2);

    project.Write({{"Floor", 0, R"("ludus_always_loaded":true)"}, {"Walls", 1, ""}});
    project.Import("[" + floor + "]");
    CHECK(project.CountObjects() == 2);
    CHECK(project.Planned("Floor", "action") == "update");
    CHECK(project.Planned("Floor", "declared") == R"(["always_loaded"])");
    CHECK(project.Planned("Floor", "source_node").find(R"("components":["always_loaded"])") != std::string::npos);
    const Json plan(project.Plan);
    CHECK(plan.Tree.GetCount(plan.Tree.GetMember(plan.Root, "entities")) == 3);
}

TEST_CASE("Invalid and misplaced glTF node metadata is reported with the node and a repair",
          "[scene_assets][gltf][metadata]")
{
    BestEffortResult result;
    const std::string report =
        PreviewReport(MakeSource({{"Floor", 0, R"("ludus_static_collider":"yes","ludus_always_loaded":true)"},
                                  {"Door", 0, R"("ludus_static_colider":true)"},
                                  {"Sign", 0, R"("ludus_version":2,"ludus_static_collider":true)"},
                                  {"Post", 0, R"("ludus_id":"post")"},
                                  {"Post copy", 0, R"("ludus_id":"post")"},
                                  {"Bad id", 0, R"("ludus_id":7)"},
                                  {"", 0, std::string(STATIC_COLLIDER)},
                                  {"Plain", 0, R"("artist_note":"leave","ludus":true)"}},
                                 R"(,"extras":{"ludus_id":"file"})"),
                      result);
    CHECK(report.find(R"(node \"Floor\": ludus_static_collider must be true or false)") != std::string::npos);
    CHECK(report.find("set the custom property's type to Boolean") != std::string::npos);
    CHECK(report.find(R"(node \"Door\": unknown property ludus_static_colider. Remove it or use )") !=
          std::string::npos);
    CHECK(report.find(R"(node \"Sign\": this Ludus reads ludus_version 1 only)") != std::string::npos);
    CHECK(report.find(R"(node \"Post copy\": ludus_id \"post\" already belongs to node \"Post\")") !=
          std::string::npos);
    CHECK(report.find(R"(node \"Bad id\": ludus_id must be text of 1 to 64 bytes)") != std::string::npos);
    CHECK(report.find("the unnamed node nodes[6] or a parent is unnamed") != std::string::npos);
    CHECK(report.find("artist_note") == std::string::npos);
    // Seven nodes have their own object; Plain has no property of the vocabulary and stays merged.
    REQUIRE(result.Objects.GetSize() == 8);
    CHECK(result.Objects[0].Key.GetView() == "material:Stone");
    CHECK(result.Objects[1].Key.GetView() == "node:Floor");
    CHECK(result.Objects[1].Components == ALWAYS_LOADED_BIT);
    CHECK(result.Objects[1].UnreadComponents == STATIC_COLLIDER_BIT);
    CHECK(result.Objects[2].Components == 0);
    CHECK(result.Objects[3].Components == 0);
    CHECK(result.Objects[3].UnreadComponents == (STATIC_COLLIDER_BIT | ALWAYS_LOADED_BIT));
    CHECK(result.Objects[4].Key.GetView() == "id:post");
    CHECK(result.Objects[5].Key.GetView() == "node:Post copy");
    CHECK(result.Objects[7].Key.GetView() == "node:#6");
    CHECK(result.Objects[7].Name.IsEmpty() == true);
}

TEST_CASE("Node keys tell hierarchy, separators and same-named siblings apart", "[scene_assets][gltf][metadata]")
{
    BestEffortResult result;
    const std::string source =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[)"
        R"({"name":"Room","children":[1,2,3,4],"extras":{"ludus_static_collider":true}},)"
        R"({"name":"Crate","mesh":0,"extras":{"ludus_static_collider":true}},)"
        R"({"name":"Crate","mesh":0,"extras":{"ludus_static_collider":false}},)"
        R"({"name":"A/B~C#D","mesh":0,"extras":{"ludus_static_collider":true}},)"
        R"({"name":")" +
        std::string(300, 'n') +
        R"(","mesh":1,"extras":{"ludus_static_collider":true}}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}}],"extras":{"ludus_static_collider":true}},)"
        R"({"primitives":[{"attributes":{"POSITION":0}},{"attributes":{"POSITION":0},"material":0}]}],)"
        R"("materials":[{"name":"Paint"}],)"
        R"("buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,)"
        R"(AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAAAAAAIC/"}],"bufferViews":[{"buffer":0,"byteLength":36}],)"
        R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"}]})";
    const std::string report = PreviewReport(source, result);
    REQUIRE(result.Objects.GetSize() == 5);
    CHECK(result.Objects[0].Key.GetView() == "node:Room/Crate");
    CHECK(result.Objects[1].Key.GetView() == "node:Room/Crate#2");
    CHECK(result.Objects[1].Components == 0);
    CHECK(result.Objects[2].Key.GetView() == "node:Room/A~1B~0C~2D");
    const std::string longKey(result.Objects[3].Key.GetView());
    CHECK(longKey.starts_with("node-sha256:") == true);
    CHECK(longKey.size() <= MAX_SOURCE_KEY_BYTES);
    CHECK(result.Objects[4].Key.GetView() == longKey + "/#2");
    CHECK(report.find(R"(node \"Room\" has no mesh, so its ludus_ properties are ignored)") != std::string::npos);
    CHECK(report.find("ludus_static_collider applies to a node only. In Blender, add it under Object Properties") !=
          std::string::npos);
    CHECK(report.find(R"(node \"Crate\" or a parent is unnamed or shares its name with a sibling)") !=
          std::string::npos);
}

TEST_CASE("Too many separate nodes fail the import with a repair", "[scene_assets][gltf][metadata]")
{
    Array<SourceNode> nodes;
    for (uint32 i = 0; i < 257; ++i)
    {
        REQUIRE(nodes.TryAdd({"Node " + std::to_string(i), 0, std::string(STATIC_COLLIDER)}) == true);
    }
    const std::string work = ludus::scene_cook_tests::MakeScratchDirectory("ludus-node-metadata");
    const std::string entry = JoinPath(work, "scene.gltf");
    WriteFile(entry, MakeSource({nodes.GetData(), nodes.GetSize()}));
    BestEffortOptions options;
    options.IsDryRun = true;
    BestEffortResult result;
    CookError error;
    REQUIRE(ImportGltfBestEffort(entry, options, result, error) == false);
    CHECK(std::string(error.Message.View()).find("need 257 meshes of 256") != std::string::npos);
    CHECK(std::string(error.Message.View()).find("remove the ludus_ properties") != std::string::npos);
    REQUIRE(nodes.TryResize(256) == true);
    WriteFile(entry, MakeSource(nodes));
    CHECK(ImportGltfBestEffort(entry, options, result, error) == true);
    // A view without storage is refused, not read.
    options.SeparateNodeKeys = {nullptr, 1};
    CHECK(ImportGltfBestEffort(entry, options, result, error) == false);
    CHECK(std::string(error.Message.View()).find("SeparateNodeKeys") != std::string::npos);
}
