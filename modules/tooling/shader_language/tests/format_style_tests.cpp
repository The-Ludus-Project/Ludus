#include <ludus/tooling/shader_language/format_style.hpp>
#include <ludus/tooling/shader_language/formatter.hpp>

#include "internal/format_style.hpp"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::tooling::shader_language;

[[nodiscard]] BorrowedView<const char> View(std::string_view text)
{
    return {text.data(), text.size()};
}

TEST_CASE("An untitled shader uses the complete preset without opening a root", "[shader][style]")
{
    filesystem::Directory root;
    FormatStyle style;
    REQUIRE(ResolveFormatStyle(root, {}, ShaderDialect::Lusl, style) == Status::Ready);
    CHECK(style.Probes.IsEmpty() == true);
    CHECK(style.Diagnostics.IsEmpty() == true);
    for (const StyleProperty& property : style.Properties)
    {
        CHECK(property.Path.GetView() == "Ludus");
        CHECK(property.Line == 0);
        CHECK(style.FindOrNull(View(property.Key.GetView())) == &property);
    }
    const StyleProperty* widthOrNull = style.FindOrNull(View("ColumnLimit"));
    REQUIRE(widthOrNull != nullptr);
    CHECK(widthOrNull->Value.GetView() == "120");
    const StyleProperty* safeguardOrNull = style.FindOrNull(View("Ludus.Wrapping.MaxAlignmentColumn"));
    REQUIRE(safeguardOrNull != nullptr);
    CHECK(safeguardOrNull->Value.GetView() == "80");
    const Sha256Digest revision = style.Revision;
    REQUIRE(ResolveFormatStyle(root, {}, ShaderDialect::Slang, style) == Status::Ready);
    CHECK(style.Revision != revision);
    FormatResult result;
    CHECK(FormatSource(View("float32 f();"), style, result) == Status::InvalidRequest);
    CHECK(ResolveFormatStyle(root, View("../draft.lusl"), ShaderDialect::Lusl, style) == Status::Failed);
    CHECK(style.FindOrNull(View("ColumnLimit")) == nullptr);
    CHECK(FormatSource(View("float32 f();"), style, result) == Status::InvalidRequest);
    CHECK(result.Text.IsEmpty() == true);
}

TEST_CASE("A property row keeps its complete origin, disposition and repair", "[shader][style]")
{
    StyleProperty property;
    REQUIRE(property.Path.TryAssign(".clang-format") == StringStatus::Ok);
    property.Line = 12;
    REQUIRE(property.Key.TryAssign("SortIncludes") == StringStatus::Ok);
    REQUIRE(property.Value.TryAssign("CaseSensitive") == StringStatus::Ok);
    StyleRowText row = DescribeStyleProperty(property);
    CHECK(row.GetView() == ".clang-format:12: SortIncludes = CaseSensitive");
    property.Disposition = StyleDisposition::Protected;
    REQUIRE(property.Repair.TryAssign("Remove it.") == StringStatus::Ok);
    row = DescribeStyleProperty(property);
    CHECK(row.GetView() == ".clang-format:12: SortIncludes = CaseSensitive [protected] Remove it.");
    // The longest fields and line number still fit, so a reader never sees a clipped row.
    while (property.Path.TryAppend("p") == StringStatus::Ok)
    {
    }
    while (property.Key.TryAppend("k") == StringStatus::Ok)
    {
    }
    while (property.Value.TryAppend("v") == StringStatus::Ok)
    {
    }
    while (property.Repair.TryAppend("r") == StringStatus::Ok)
    {
    }
    property.Line = static_cast<usize>(-1);
    property.Disposition = StyleDisposition::Inapplicable;
    row = DescribeStyleProperty(property);
    CHECK(row.GetView().starts_with(property.Path.GetView()) == true);
    CHECK(row.GetView().ends_with(property.Repair.GetView()) == true);
    CHECK(row.GetView().find(" = CaseSensitivev") != std::string_view::npos);
}

TEST_CASE("Imported warnings are bounded and the final shader policy owns their severity", "[shader][style]")
{
    namespace configuration = ludus::tooling::shader_language::internal;
    Array<configuration::StyleLayer> layers;
    REQUIRE(layers.TryResize(1) == true);
    configuration::StyleLayer& layer = layers[0];
    layer.IsClang = true;
    layer.CommonSection = 1;
    for (usize i = 0; i <= configuration::MAX_STYLE_DIAGNOSTICS; ++i)
    {
        configuration::StyleEntry entry;
        entry.Section = 1;
        for (usize j = 0; j <= i; ++j)
        {
            REQUIRE(entry.Property.Key.TryAppend("a") == StringStatus::Ok);
        }
        REQUIRE(layer.Entries.TryAdd(entry) == true);
    }
    FormatStyle style;
    REQUIRE(configuration::ApplyStyleLayers(layers, style) == Status::Ready);
    CHECK(style.Diagnostics.GetSize() == configuration::MAX_STYLE_DIAGNOSTICS);
}
} // namespace
