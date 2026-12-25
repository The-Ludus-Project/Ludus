#include <ludus/ui/document.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/localization/catalog.hpp>

#include "fixture.hpp"

#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::ui;
constexpr std::string_view PANEL = R"({
  "version":1, "default":"day",
  "themes":{"day":{"surface":[0,0,0],"normal":[0,0,128],"focused":[255,0,0],
    "disabled":[0,0,0],"text":[255,255,255],"ring":[0,255,0]}},
  "source":{"menu/play":"Play"},"translations":{"de":{"menu/play":"Spielen"}},
  "nodes":[
    {"id":1,"parent":0,"role":"group","label":"menu/play","asset":"","bounds":[0,0,240,100],
     "minimum":0,"gap":6,"enabled":true,"focused":null},
    {"id":2,"parent":1,"role":"button","label":"menu/play","asset":"star","bounds":[0,0,100,50],
     "minimum":80,"gap":0,"enabled":true,"focused":[0,255,0]},
    {"id":3,"parent":1,"role":"button","label":"menu/play","asset":"","bounds":[120,0,100,50],
     "minimum":80,"gap":0,"enabled":true,"focused":null}
  ]})";
constexpr ludus::foundation::StaticArray<WidgetId, 2> ACTIONS{{2, 3}};
constexpr Viewport VIEW{{0, 0, 240, 100}};
constexpr Event DOWN{EventKind::PointerDown, 10, 10, 1};
constexpr Event UP{EventKind::PointerUp, 10, 10, 1};

Status ReadPanel(DocumentBindings bindings, Document& outPanel, DocumentDiagnostic& outDiagnostic)
{
    return ReadDocument({PANEL.data(), PANEL.size()}, bindings, outPanel, outDiagnostic);
}
} // namespace

TEST_CASE("Authoring binds local and catalog text without retaining input", "[ui]")
{
    Document panel;
    DocumentDiagnostic diagnostic;
    DocumentBindings bindings{ .Actions = ACTIONS, .Locale = {"de", 2} };
    REQUIRE(ReadPanel(bindings, panel, diagnostic) == Status::Ok);
    CHECK(panel.Nodes[1].Label.GetView() == "Spielen");
    CHECK(panel.Nodes[1].Asset.GetView() == "star");
    CHECK(panel.Nodes[1].Parent == 0);
    CHECK(panel.Nodes[1].Focused.G == 1);
    CHECK(panel.Nodes[2].Focused.G == 0);
    CHECK(panel.Theme.Normal.B > 0.21f);
    CHECK(panel.Theme.Normal.B < 0.22f);
    {
        ludus::localization::Catalog catalog;
        ludus::localization::Diagnostic error;
        REQUIRE(ludus::localization::PrepareCatalog(kFrenchCatalog,
                                                    ludus::foundation::GetSystemAllocationDomain(),
                                                    catalog,
                                                    error) == ludus::localization::Status::Ok);
        bindings.CatalogOrNull = &catalog;
        REQUIRE(ReadPanel(bindings, panel, diagnostic) == Status::Ok);
    }
    CHECK(panel.Nodes[1].Label.GetView() == "Jouer");
    CHECK(ReadPanel({}, panel, diagnostic) == Status::InvalidDescription);
    CHECK(diagnostic.Id == 2);
    CHECK(diagnostic.Index == 1);
    CHECK(ReadPanel({ .Actions = ACTIONS, .Locale = {"xx", 2} }, panel, diagnostic) == Status::InvalidDescription);
    CHECK(ReadDocument({nullptr, 1}, {}, panel, diagnostic) == Status::InvalidDescription);
    CHECK(ReadDocument({PANEL.data(), PANEL.size() - 1}, {}, panel, diagnostic) == Status::InvalidDescription);
    CHECK(diagnostic.Offset != kRoot);
    CHECK(panel.Nodes[1].Label.GetView() == "Jouer");
}

TEST_CASE("An authored reload never retargets the held pointer", "[ui]")
{
    Context context;
    Document panel;
    DocumentDiagnostic diagnostic;
    REQUIRE(context.TryInitialize(MAX_DOCUMENT_NODES) == Status::Ok);
    REQUIRE(ReadPanel({ .Actions = ACTIONS }, panel, diagnostic) == Status::Ok);
    REQUIRE(PublishDocument(context, panel, VIEW, diagnostic) == Status::Ok);
    REQUIRE(context.Route(DOWN).Consumed == true);
    WidgetId expectedRelease = 2;
    WidgetId expectedClick = 2;
    SECTION("The original moves and another action takes its place")
    {
        panel.Nodes[1].Bounds.X = 120;
        panel.Nodes[2].Bounds.X = 0;
        expectedRelease = 0;
        expectedClick = 3;
    }
    SECTION("A new overlapping button takes only fresh clicks")
    {
        panel.Nodes[2].Bounds.X = 0;
        expectedClick = 3;
    }
    SECTION("A decoration does not take clicks")
    {
        panel.Nodes[2].Bounds.X = 0;
        panel.Nodes[2].Kind = Role::Decoration;
    }
    SECTION("Failed fit leaves the old capture, action, focus and semantic tree intact")
    {
        panel.Nodes[1].Bounds.Width = 79;
        REQUIRE(PublishDocument(context, panel, VIEW, diagnostic) == Status::InvalidDescription);
        CHECK(diagnostic.Id == 2);
        CHECK(context.GetFocused() == 2);
        CHECK(context.GetSemanticNodes()[1].Parent == 1);
        CHECK(context.GetLayout()[1].Bounds.Width == 100);
        CHECK(context.Route(UP).Activated == 2);
        return;
    }
    REQUIRE(PublishDocument(context, panel, VIEW, diagnostic) == Status::Ok);
    const InputResult release = context.Route(UP);
    CHECK(release.Consumed == true);
    CHECK(release.Activated == expectedRelease);
    CHECK(context.Route(DOWN).Consumed == true);
    CHECK(context.Route(UP).Activated == expectedClick);
}

TEST_CASE("V1 rejects invalid structure, colors and identity at the source boundary", "[ui]")
{
    Document panel;
    DocumentDiagnostic diagnostic;
    const DocumentBindings bindings{ .Actions = ACTIONS };
    REQUIRE(ReadPanel(bindings, panel, diagnostic) == Status::Ok);
    ludus::foundation::StaticArray<char, PANEL.size()> bytes{};
    for (usize i = 0; i < PANEL.size(); ++i)
    {
        bytes[i] = PANEL[i];
    }
    const auto corrupt = [&](std::string_view field, char replacement) {
        const usize start = PANEL.find(field);
        REQUIRE(start != std::string_view::npos);
        bytes[start + field.size() - 1] = replacement;
    };
    Status expected = Status::InvalidDescription;
    usize expectedIndex = kRoot;
    SECTION("Future version")
    {
        corrupt("\"version\":1", '2');
    }
    SECTION("Out of range RGB byte")
    {
        corrupt("[255", '6');
    }
    SECTION("Forward group reference")
    {
        corrupt("\"parent\":1", '3');
        expectedIndex = 1;
    }
    SECTION("Duplicate ID")
    {
        corrupt("\"id\":3", '2');
        expected = Status::DuplicateId;
        expectedIndex = 2;
    }
    SECTION("Zero extent")
    {
        corrupt("[0,0,100,5", ' ');
        expectedIndex = 1;
    }
    CHECK(ReadDocument({bytes.GetData(), bytes.GetSize()}, bindings, panel, diagnostic) == expected);
    CHECK(diagnostic.Index == expectedIndex);
    CHECK(diagnostic.Repair[0] != '\0');
    CHECK(panel.Nodes[2].Id == 3);
    CHECK(panel.Nodes[1].Label.GetView() == "Play");
    REQUIRE(ReadPanel(bindings, panel, diagnostic) == Status::Ok);
    CHECK(diagnostic.Index == kRoot);
    CHECK(diagnostic.Repair[0] == '\0');
}
