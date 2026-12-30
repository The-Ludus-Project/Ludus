#pragma once

#include <ludus/tooling/shader_language/format_style.hpp>

namespace ludus::tooling::shader_language::internal
{
using namespace foundation;

inline constexpr usize MAX_STYLE_ENTRIES = 1024;
inline constexpr usize MAX_STYLE_DIAGNOSTICS = 32;

struct StyleEntry final
{
    StyleProperty Property;
    usize Section = 0;
    bool IsMap = false;
    bool IsList = false;
};

struct StyleLayer final
{
    Array<StyleEntry> Entries;
    bool IsClang = false;
    usize CppSection = 0;
    usize CommonSection = 0;
    StyleProperty Base;
    Array<StyleBinding>* BindingsOrNull = nullptr;
};

[[nodiscard]] Status RejectStyle(FormatStyle& inoutStyle, StyleProperty property, std::string_view repair) noexcept;
[[nodiscard]] Status ReadStyleMapping(std::string_view text, StyleLayer& inoutLayer, FormatStyle& inoutStyle) noexcept;
[[nodiscard]] Status ApplyStyleLayers(const Array<StyleLayer>& layers, FormatStyle& inoutStyle) noexcept;
[[nodiscard]] std::string_view ReadStyleValue(const FormatStyle* styleOrNull, std::string_view key) noexcept;
[[nodiscard]] usize ReadStyleWidth(const FormatStyle* styleOrNull, std::string_view key) noexcept;
} // namespace ludus::tooling::shader_language::internal
