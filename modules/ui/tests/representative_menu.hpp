#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/ui/virtual_list.hpp>

namespace ludus::ui::fixture
{
inline constexpr usize TOTAL_ROWS = 1024;
inline constexpr usize MAX_SLOTS = 32;
inline constexpr usize CACHE_ENTRIES = 32;
inline constexpr usize SECTION_COUNT = 8;
inline constexpr usize ROWS_PER_SECTION = TOTAL_ROWS / SECTION_COUNT;
inline constexpr float32 VIEWPORT_WIDTH = 480.0f;
inline constexpr float32 VIEWPORT_HEIGHT = 360.0f;
inline constexpr float32 ROW_GAP = 4.0f;
inline constexpr WidgetId FIRST_SECTION_ID = 5000;
inline constexpr foundation::StaticArray<const char*, SECTION_COUNT>
    LABELS{"Audio", "Controls", "Display", "Graphics", "HUD", "Network", "Privacy", "System"};
using MenuRows = foundation::StaticArray<ListRow, TOTAL_ROWS>;
using MenuSections = foundation::StaticArray<ListSection, SECTION_COUNT>;

inline void FillRepresentativeMenu(MenuRows& outRows, MenuSections& outSections, bool isRepeatedTemplate) noexcept
{
    constexpr WidgetId FIRST_ROW_ID = 1000;
    constexpr float32 MINIMUM_HEIGHT = 28;
    constexpr usize HEIGHT_VARIANTS = 5;
    constexpr usize HEIGHT_STEP = 10;
    constexpr usize TEMPLATE_VARIANTS = 4;
    for (usize index = 0; index < TOTAL_ROWS; ++index)
    {
        outRows[index] =
        {
            .Id = FIRST_ROW_ID + index,
            .ContentRevision = 1 + (isRepeatedTemplate == true ? index % TEMPLATE_VARIANTS : index),
            // A shared layout must have the same measured height as every row using it.
            .TemplateKey = 1 + index % HEIGHT_VARIANTS,
            .Height = MINIMUM_HEIGHT + static_cast<float32>((index % HEIGHT_VARIANTS) * HEIGHT_STEP),
        };
    }
    for (usize index = 0; index < SECTION_COUNT; ++index)
    {
        usize length = 0;
        while (LABELS[index][length] != '\0')
        {
            ++length;
        }
        outSections[index] =
        {
            .Id = FIRST_SECTION_ID + index,
            .FirstRow = index * ROWS_PER_SECTION,
            .RowCount = ROWS_PER_SECTION,
            .Label = {LABELS[index], length},
        };
    }
}
} // namespace ludus::ui::fixture
