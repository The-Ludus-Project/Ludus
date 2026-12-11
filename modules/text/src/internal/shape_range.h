#pragma once

#include <ludus/text/font_system.h>

namespace ludus::text::internal
{
/// Bounded ASCII tag validation before passing counted bytes to HarfBuzz.
[[nodiscard]] bool IsLanguageTag(std::string_view language) noexcept;

/// Shapes a validated item within its line, retaining context and reporting run-relative clusters.
[[nodiscard]] Status ShapeRange(FontSystem& inoutSystem,
                                FontId font,
                                std::string_view line,
                                uint32 begin,
                                uint32 end,
                                const RunSpec& spec,
                                LayoutId& outLayout) noexcept;

/// The paragraph budget shares the existing Text input limit.
[[nodiscard]] uint32 GetMaximumTextBytes(const FontSystem& system) noexcept;

/// Blocks destruction of the system while paragraph owners borrow it.
void RetainParagraph(FontSystem& inoutSystem) noexcept;
void ReleaseParagraph(FontSystem& inoutSystem) noexcept;
} // namespace ludus::text::internal
