#include "player_graph_bindings.h"
#include "test_files.hpp"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <catch2/catch_test_macros.hpp>

#include <span>
#include <string_view>

namespace
{
using namespace ludus;
using namespace ludus::first_person;
using foundation::String;
using foundation::StringStatus;
using foundation::uint8;
using foundation::usize;

// Three distinct runtimes; each digest is the SHA-256 of the bytes beside it.
constexpr std::string_view MENU_BYTES = "menu-flat-runtime";
constexpr std::string_view MAIN_BYTES = "main-default-runtime";
constexpr std::string_view INK_BYTES = "ink-outline-runtime";
constexpr std::string_view MENU = "0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e";
constexpr std::string_view MAIN = "68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f";
constexpr std::string_view INK = "4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111";
constexpr std::string_view TITLE = "assets/title.world.json";
constexpr std::string_view GALLERY = "assets/gallery.world.json";

// The design's Title and Gallery Worlds: Title starts with Menu/Flat and may use Illustration or Engine
// Raster; Gallery starts with Main/Default and may use Illustration. The package carries Menu's bytes for
// Title, so Gallery must still deny Menu.
constexpr std::string_view TABLE = R"({"format":"LudusBoundGraphs","version":1,"scope":"project",
"binding":{"source":"file","sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
"profile":"metal",
"targets":[
 {"kind":"world","path":"assets/gallery.world.json","source":"target",
  "default":{"graph":"main","configuration":"Default"},
  "choices":[{"graph":"main","configuration":"Default","artifact":"68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f"},
             {"graph":"ink","configuration":"Outline","artifact":"4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111"}]},
 {"kind":"world","path":"assets/title.world.json","source":"target",
  "default":{"graph":"menu","configuration":"Flat"},
  "choices":[{"graph":"menu","configuration":"Flat","artifact":"0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e"},
             {"graph":"ink","configuration":"Outline","artifact":"4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111"},
             {"graph":"engine:raster","configuration":"Default","artifact":null}]}],
"graphs":{
 "engine:raster":{"root":null,"manifest":null,"default_configuration":"Default","generation":null,"sources":{}},
 "ink":{"root":"graphs/Illustration/main.lurender.json","manifest":"graphs/Illustration/main.lushader.json",
        "default_configuration":"Outline","generation":"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
        "sources":{"graphs/Illustration/main.lurender.json":"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"}},
 "main":{"root":"graphs/Main/main.lurender.json","manifest":"graphs/Main/main.lushader.json",
         "default_configuration":"Default","generation":"dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd","sources":{}},
 "menu":{"root":"graphs/Menu/main.lurender.json","manifest":"graphs/Menu/main.lushader.json",
         "default_configuration":"Flat","generation":"eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee","sources":{}}},
"artifacts":{
 "0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e":{"runtime":"graphs/0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e.lurgrt","names":"graphs/0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e.lurgrt.resources.json","interface_identity":"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff","profiles":["metal","spirv"]},
 "68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f":{"runtime":"graphs/68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f.lurgrt","names":"graphs/68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f.lurgrt.resources.json","interface_identity":"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff","profiles":["metal"]},
 "4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111":{"runtime":"graphs/4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111.lurgrt","names":"graphs/4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111.lurgrt.resources.json","interface_identity":"ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff","profiles":["metal"]}},
"payloads":[
 {"path":"graphs/0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e.lurgrt","bytes":17,"sha256":"0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e"},
 {"path":"graphs/0a5419fcab1fe5b231e1fc0bdc6c770405091a6882304d3e040956d450b0ab7e.lurgrt.resources.json","bytes":2,"sha256":"1111111111111111111111111111111111111111111111111111111111111111"},
 {"path":"graphs/4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111.lurgrt","bytes":19,"sha256":"4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111"},
 {"path":"graphs/4d2364cac741843d010bcbaa6368f0dfe5486f401dd2a133dc9d17c01693c111.lurgrt.resources.json","bytes":2,"sha256":"1111111111111111111111111111111111111111111111111111111111111111"},
 {"path":"graphs/68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f.lurgrt","bytes":20,"sha256":"68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f"},
 {"path":"graphs/68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f.lurgrt.resources.json","bytes":2,"sha256":"1111111111111111111111111111111111111111111111111111111111111111"}]})";

/// Copy `table` with the first occurrence of `from` replaced by `to`; fails the test when `from` is absent.
String Replace(std::string_view table, std::string_view from, std::string_view to)
{
    const usize at = table.find(from);
    REQUIRE(at != std::string_view::npos);
    String result;
    const std::string_view parts[] = {table.substr(0, at), to, table.substr(at + from.size())};
    REQUIRE(result.TryAppendMany(parts) == StringStatus::Ok);
    return result;
}

std::span<const uint8> AsBytes(std::string_view text)
{
    return {reinterpret_cast<const uint8*>(text.data()), text.size()};
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): a path then its contents, named at every call.
void WriteText(const String& directory, std::string_view relative, std::string_view text)
{
    String path;
    const std::string_view parts[] = {directory.GetView(), "/", relative};
    REQUIRE(path.TryAppendMany(parts) == StringStatus::Ok);
    REQUIRE(test_support::WriteFile(path.GetView(), AsBytes(text)) == true);
}

void WriteRuntime(const String& directory, std::string_view artifact, std::string_view bytes)
{
    String relative;
    const std::string_view parts[] = {"graphs/", artifact, ".lurgrt"};
    REQUIRE(relative.TryAppendMany(parts) == StringStatus::Ok);
    WriteText(directory, relative.GetView(), bytes);
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/// A scratch package directory holding the table and every runtime.
struct PackageDirectory final
{
    String Path;
    PackageDirectory()
    {
        REQUIRE(test_support::CreateScratchDirectory("ludus-bound-graphs", Path) == true);
        String graphs;
        const std::string_view parts[] = {Path.GetView(), "/graphs"};
        REQUIRE(graphs.TryAppendMany(parts) == StringStatus::Ok);
        REQUIRE(test_support::CreateDirectories(graphs.GetView()) == true);
        WriteText(Path, BOUND_GRAPH_TABLE, TABLE);
        WriteRuntime(Path, MENU, MENU_BYTES);
        WriteRuntime(Path, MAIN, MAIN_BYTES);
        WriteRuntime(Path, INK, INK_BYTES);
    }
    ~PackageDirectory()
    {
        static_cast<void>(test_support::RemoveTree(Path.GetView()));
    }
    PackageDirectory(const PackageDirectory&) = delete;
    PackageDirectory& operator=(const PackageDirectory&) = delete;
};
} // namespace

TEST_CASE("Each World starts with its own default and the table records its binding revision", "[world-graph-bindings]")
{
    PlayerGraphBindings bindings;
    REQUIRE(bindings.Decode(TABLE) == BoundGraphStatus::Ok);
    CHECK(bindings.GetBindingRevision() == "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    CHECK(bindings.GetProfile() == "metal");

    BoundGraphChoice title;
    REQUIRE(bindings.SelectWorld(TITLE, {}, title) == BoundGraphStatus::Ok);
    CHECK(title.Graph == "menu");
    CHECK(title.Configuration == "Flat");
    CHECK(title.Artifact == MENU);
    CHECK(title.RuntimeBytes == MENU_BYTES.size());

    BoundGraphChoice gallery;
    REQUIRE(bindings.SelectWorld(GALLERY, {}, gallery) == BoundGraphStatus::Ok);
    CHECK(gallery.Graph == "main");
    CHECK(gallery.Artifact == MAIN);

    // Switching roots without a configuration uses the graph's declared default.
    BoundGraphChoice ink;
    REQUIRE(bindings.SelectWorld(GALLERY, { .Graph = "ink", .Configuration = {} }, ink) == BoundGraphStatus::Ok);
    CHECK(ink.Configuration == "Outline");
    CHECK(ink.Artifact == INK);

    BoundGraphChoice raster;
    REQUIRE(bindings.SelectWorld(TITLE, { .Graph = BOUND_GRAPH_ENGINE_RASTER, .Configuration = {} }, raster) ==
            BoundGraphStatus::Ok);
    CHECK(raster.IsEngineRaster() == true);
    CHECK(bindings.HasProfile(raster, "metal") == true);

    foundation::Array<BoundGraphChoice> choices;
    REQUIRE(bindings.ListWorldChoices(TITLE, choices) == BoundGraphStatus::Ok);
    CHECK(choices.GetSize() == 3);
}

TEST_CASE("A World cannot select a graph another World ships, an unknown configuration or an unlisted World",
          "[world-graph-bindings]")
{
    PlayerGraphBindings bindings;
    REQUIRE(bindings.Decode(TABLE) == BoundGraphStatus::Ok);
    BoundGraphChoice choice;
    choice.Graph = "unchanged";
    // The table carries Menu's bytes for Title; Gallery still denies it.
    CHECK(bindings.SelectWorld(GALLERY, { .Graph = "menu", .Configuration = {} }, choice) == BoundGraphStatus::Denied);
    CHECK(bindings.SelectWorld(GALLERY, { .Graph = "menu", .Configuration = "Flat" }, choice) ==
          BoundGraphStatus::Denied);
    CHECK(bindings.SelectWorld(GALLERY, { .Graph = BOUND_GRAPH_ENGINE_RASTER, .Configuration = {} }, choice) ==
          BoundGraphStatus::Denied);
    CHECK(bindings.SelectWorld(TITLE, { .Graph = "menu", .Configuration = "Missing" }, choice) ==
          BoundGraphStatus::Denied);
    CHECK(bindings.SelectWorld(TITLE, { .Graph = "absent", .Configuration = {} }, choice) == BoundGraphStatus::Denied);
    CHECK(bindings.SelectWorld("assets/new.world.json", {}, choice) == BoundGraphStatus::OutOfScope);
    CHECK(choice.Graph == "unchanged");
    foundation::Array<BoundGraphChoice> choices;
    CHECK(bindings.ListWorldChoices("assets/new.world.json", choices) == BoundGraphStatus::OutOfScope);
}

TEST_CASE("Corrupt, unsupported and inconsistent tables are rejected and preserve the loaded table",
          "[world-graph-bindings]")
{
    PlayerGraphBindings bindings;
    REQUIRE(bindings.Decode(TABLE) == BoundGraphStatus::Ok);
    struct Mutation final
    {
        std::string_view From;
        std::string_view To;
        BoundGraphStatus Status;
    };
    const Mutation mutations[] = {
        {R"("version":1)", R"("version":3)", BoundGraphStatus::UnsupportedVersion},
        // Version 2 adds sections and one choice field.
        {R"("version":1)", R"("version":2)", BoundGraphStatus::Malformed},
        {R"("format":"LudusBoundGraphs")", R"("format":"LudusDeviceDemo")", BoundGraphStatus::UnsupportedVersion},
        {R"("scope":"project")", R"("scope":"project","extra":1)", BoundGraphStatus::Malformed},
        {R"("scope":"project")", R"("scope":"everything")", BoundGraphStatus::Malformed},
        // A corrupt choice identity: not hexadecimal, not a carried artifact.
        {R"("artifact":"68ac1f87)", R"("artifact":"68AC1F87)", BoundGraphStatus::Malformed},
        {R"("default":{"graph":"menu","configuration":"Flat"})",
         R"("default":{"graph":"main","configuration":"Default"})",
         BoundGraphStatus::Malformed},
        {R"("path":"assets/gallery.world.json")", R"("path":"assets/zoo.world.json")", BoundGraphStatus::Malformed},
        {R"("path":"assets/gallery.world.json")", R"("path":"../gallery.world.json")", BoundGraphStatus::Malformed},
        {R"("path":"assets/gallery.world.json")", R"("path":"assets/gallery.json")", BoundGraphStatus::Malformed},
        {R"("source":"target")", R"("source":"discovered")", BoundGraphStatus::Malformed},
        {R"("profile":"metal")", R"("profile":"dxil")", BoundGraphStatus::Malformed},
        {R"("configuration":"Default","artifact":null)",
         R"("configuration":"Flat","artifact":null)",
         BoundGraphStatus::Malformed},
        {R"({"graph":"engine:raster","configuration":"Default","artifact":null})",
         R"({"graph":"main","configuration":"Default","artifact":"68ac1f87f77e4cb4524fee3f46c5d90da885f55f278327dcda7474fc119c224f"})",
         BoundGraphStatus::Malformed},
        {R"("bytes":17,)", R"("bytes":"17",)", BoundGraphStatus::Malformed},
        {"{\"format\"", "[{\"format\"", BoundGraphStatus::Malformed},
    };
    for (const Mutation& mutation : mutations)
    {
        const String table = Replace(TABLE, mutation.From, mutation.To);
        INFO(mutation.To);
        CHECK(bindings.Decode(table.GetView()) == mutation.Status);
    }
    // Every rejection preserved the previously verified table.
    BoundGraphChoice title;
    REQUIRE(bindings.SelectWorld(TITLE, {}, title) == BoundGraphStatus::Ok);
    CHECK(title.Graph == "menu");
}

TEST_CASE("A legacy table reports the legacy revision", "[world-graph-bindings]")
{
    const String table = Replace(
        TABLE,
        R"("binding":{"source":"file","sha256":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"})",
        R"("binding":{"source":"legacy","sha256":null})");
    PlayerGraphBindings bindings;
    REQUIRE(bindings.Decode(table.GetView()) == BoundGraphStatus::Ok);
    CHECK(bindings.GetBindingRevision() == BOUND_GRAPH_LEGACY_REVISION);
}

TEST_CASE("Runtimes are read only with their recorded size and content identity", "[world-graph-bindings]")
{
    PackageDirectory package;
    PlayerGraphBindings bindings;
    REQUIRE(bindings.Load(package.Path.GetView()) == BoundGraphStatus::Ok);

    BoundGraphChoice title;
    REQUIRE(bindings.SelectWorld(TITLE, {}, title) == BoundGraphStatus::Ok);
    foundation::Array<uint8> bytes;
    REQUIRE(bindings.ReadRuntime(title, bytes) == BoundGraphStatus::Ok);
    CHECK(std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()) == MENU_BYTES);

    BoundGraphChoice raster;
    REQUIRE(bindings.SelectWorld(TITLE, { .Graph = BOUND_GRAPH_ENGINE_RASTER, .Configuration = {} }, raster) ==
            BoundGraphStatus::Ok);
    CHECK(bindings.ReadRuntime(raster, bytes) == BoundGraphStatus::Unreadable);

    // Same size, other bytes: the content identity no longer matches.
    WriteRuntime(package.Path, MAIN, "main-DEFAULT-runtime");
    BoundGraphChoice gallery;
    REQUIRE(bindings.SelectWorld(GALLERY, {}, gallery) == BoundGraphStatus::Ok);
    foundation::Array<uint8> damaged;
    CHECK(bindings.ReadRuntime(gallery, damaged) == BoundGraphStatus::Damaged);
    CHECK(damaged.GetSize() == 0);

    WriteRuntime(package.Path, MAIN, "short");
    CHECK(bindings.ReadRuntime(gallery, damaged) == BoundGraphStatus::Damaged);
}

namespace
{
constexpr std::string_view LOGIC_BYTES = "main-default-logic";
constexpr std::string_view LOGIC = "5617841a577dfae9797f56e15d83b5362dacaddbcca40bed2ee7820af44c4705";

/// The table as a cook with render scripts on Main writes it.
String MakeLogicTable()
{
    String table = Replace(TABLE, R"("version":1)", R"("version":2)");
    String logic;
    const std::string_view choice[] = {R"(224f","logic":")", LOGIC, R"("},)"};
    REQUIRE(logic.TryAppendMany(choice) == StringStatus::Ok);
    table = Replace(table.GetView(), R"(224f"},)", logic.GetView());
    // Every other choice states that it has none.
    table = Replace(table.GetView(), R"(ab7e"},)", R"(ab7e","logic":null},)");
    table = Replace(table.GetView(), R"(c111"}]},)", R"(c111","logic":null}]},)");
    table = Replace(table.GetView(), R"(c111"},)", R"(c111","logic":null},)");
    table = Replace(table.GetView(), R"("artifact":null})", R"("artifact":null,"logic":null})");
    String sections;
    const std::string_view parts[] = {
        R"(,"flavor":"shipping","logic":{")",
        LOGIC,
        R"(":{"path":"logic/)",
        LOGIC,
        R"(.lurlogic","artifact":")",
        MAIN,
        R"(","plan":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","registry":null,"operations":2}},)",
        R"("scripts":{"ludus.render-scripts.json":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},)",
        R"("payloads":[{"path":"logic/)",
        LOGIC,
        R"(.lurlogic","bytes":18,"sha256":")",
        LOGIC,
        R"("},)"};
    REQUIRE(sections.TryAppendMany(parts) == StringStatus::Ok);
    return Replace(table.GetView(),
                   R"(,
"payloads":[)",
                   sections.GetView());
}
} // namespace

TEST_CASE("Render logic belongs to its choice and is read with its content identity", "[world-graph-bindings]")
{
    PackageDirectory package;
    const String table = MakeLogicTable();
    WriteText(package.Path, BOUND_GRAPH_TABLE, table.GetView());
    String directory;
    const std::string_view parts[] = {package.Path.GetView(), "/logic"};
    REQUIRE(directory.TryAppendMany(parts) == StringStatus::Ok);
    REQUIRE(test_support::CreateDirectories(directory.GetView()) == true);
    String relative;
    const std::string_view name[] = {"logic/", LOGIC, ".lurlogic"};
    REQUIRE(relative.TryAppendMany(name) == StringStatus::Ok);
    WriteText(package.Path, relative.GetView(), LOGIC_BYTES);

    PlayerGraphBindings bindings;
    REQUIRE(bindings.Load(package.Path.GetView()) == BoundGraphStatus::Ok);
    CHECK(bindings.IsShipping() == true);
    BoundGraphChoice title;
    REQUIRE(bindings.SelectWorld(TITLE, {}, title) == BoundGraphStatus::Ok);
    CHECK(title.HasLogic() == false);
    foundation::Array<uint8> bytes;
    CHECK(bindings.ReadLogic(title, bytes) == BoundGraphStatus::Unreadable);
    BoundGraphChoice gallery;
    REQUIRE(bindings.SelectWorld(GALLERY, {}, gallery) == BoundGraphStatus::Ok);
    REQUIRE(gallery.HasLogic() == true);
    REQUIRE(bindings.ReadLogic(gallery, bytes) == BoundGraphStatus::Ok);
    CHECK(std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()) == LOGIC_BYTES);
    WriteText(package.Path, relative.GetView(), "main-DEFAULT-logic");
    CHECK(bindings.ReadLogic(gallery, bytes) == BoundGraphStatus::Damaged);
}

TEST_CASE("A table with inconsistent render logic is rejected", "[world-graph-bindings]")
{
    const String table = MakeLogicTable();
    PlayerGraphBindings bindings;
    REQUIRE(bindings.Decode(table.GetView()) == BoundGraphStatus::Ok);
    const std::string_view mutations[][2] = {
        {R"("flavor":"shipping",)", ""},
        {R"("flavor":"shipping")", R"("flavor":"debug")"},
        {R"("ludus.render-scripts.json":)", R"("meter.luau":)"},
        {R"("operations":2)", R"("operations":0)"},
        {R"("registry":null)", R"("registry":"none")"},
        {R"("path":"logic/)", R"("path":"graphs/)"},
        {R"("bytes":18,)", R"("bytes":-1,)"},
        // A choice names the logic of another graph, or no choice names it.
        {R"(ab7e","logic":null})",
         R"(ab7e","logic":"5617841a577dfae9797f56e15d83b5362dacaddbcca40bed2ee7820af44c4705"})"},
        {R"("logic":"5617841a577dfae9797f56e15d83b5362dacaddbcca40bed2ee7820af44c4705")", R"("logic":null)"},
        {R"("artifact":null,"logic":null)", R"("artifact":null)"},
    };
    for (const std::string_view(&mutation)[2] : mutations)
    {
        INFO(mutation[1]);
        const String mutated = Replace(table.GetView(), mutation[0], mutation[1]);
        CHECK(bindings.Decode(mutated.GetView()) == BoundGraphStatus::Malformed);
    }
}

TEST_CASE("A missing or unreadable table is reported without a loaded table", "[world-graph-bindings]")
{
    PlayerGraphBindings bindings;
    CHECK(bindings.Load("/nonexistent/ludus-bound-graphs") == BoundGraphStatus::Unreadable);
    CHECK(bindings.IsLoaded() == false);
    CHECK(bindings.Decode("{") == BoundGraphStatus::Malformed);
    CHECK(bindings.IsLoaded() == false);
}
