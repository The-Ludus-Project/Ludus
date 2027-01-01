#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/ui/virtual_list.hpp>

#include "representative_menu.hpp"

namespace trials
{
using namespace ludus::ui;
using namespace ludus::ui::fixture;

inline constexpr ScrollTransition PROFILE_RANGE{0, 100};
inline constexpr ScrollTransition INVENTORY_RANGE{50, 250};
inline constexpr float32 PORTRAIT_SIZE = 104;
inline constexpr int COMPACT_HEIGHT = 64;
inline constexpr float32 SUMMARY_HEIGHT = 64;
inline constexpr int BUTTON_HEIGHT = 40;
inline constexpr float32 BUTTON_WIDTH = 108;
inline constexpr int ROW_INSET = 8;
inline constexpr int INSET = 16;
inline constexpr WidgetId DETAILS = 1;
inline constexpr WidgetId SORT = 2;
inline constexpr WidgetId HEADER_CLIP = 3;
inline constexpr usize CONTROL_COUNT = 3;

inline bool InitializeMenu(VirtualList& outList) noexcept
{
    MenuRows rows;
    MenuSections sections;
    FillRepresentativeMenu(rows, sections, true);
    return outList.TryInitialize({TOTAL_ROWS, MAX_SLOTS, SECTION_COUNT, CACHE_ENTRIES}) == Status::Ok &&
           outList.TrySetItems(rows, sections) == Status::Ok;
}

struct ProfileHeader final
{
    float32 Progress;
    float32 PortraitScale;
    float32 NameOpacity;
};

struct InventoryHeader final
{
    float32 Progress;
    float32 Height;
    float32 SummaryOpacity;
};

// Thanks to Design Spells #038, "Display picture fuses with the dynamic island in Telegram",
// https://designspells.com/spells/display-picture-fuses-with-the-dynamic-island-in-telegram
// for the shrinking portrait. Keep it in a normal header, independent of device geometry.
[[nodiscard]] LUDUS_INLINE ProfileHeader BindProfile(float32 offset, MotionMode motion) noexcept
{
    const float32 progress = PROFILE_RANGE.ComputeProgress(offset);
    const float32 presentation = motion == MotionMode::Reduced ? 1 : progress;
    return {progress, 1 - presentation * 0.5f, presentation};
}

[[nodiscard]] LUDUS_INLINE InventoryHeader BindInventory(float32 offset, MotionMode motion) noexcept
{
    const float32 progress = INVENTORY_RANGE.ComputeProgress(offset);
    const float32 opacity = motion == MotionMode::Reduced && progress < 1 ? 1 : 1 - progress;
    return {progress, COMPACT_HEIGHT + SUMMARY_HEIGHT * opacity, opacity};
}

// Thanks to Design Spells #049, "Carousel controls appear and disappear when scrolling on the Apple website",
// https://designspells.com/spells/carousel-controls-appear-and-disappear-when-scrolling-on-the-apple-website
// (0–7 s). Bind a category action to its summary and explicitly retire its input at the endpoint.
inline bool PublishInventory(Context& inoutContext, Viewport safeArea, InventoryHeader header) noexcept
{
    ludus::foundation::StaticArray<Element, CONTROL_COUNT> elements;
    Element& clip = elements[0];
    clip.Id = HEADER_CLIP;
    clip.Placement.Width = {1, Unit::Fraction};
    clip.Placement.Height = {header.Height};

    Element& details = elements[1];
    details.Id = DETAILS;
    details.Parent = 0;
    details.SemanticRole = Role::Button;
    details.Placement.Width = {BUTTON_WIDTH};
    details.Placement.Height = {BUTTON_HEIGHT};
    details.Placement.Horizontal = Align::End;
    details.Placement.OffsetX = -INSET;
    details.Placement.OffsetY = COMPACT_HEIGHT;
    details.Visible = header.SummaryOpacity > 0;
    constexpr char DETAILS_NAME[] = "Category details";
    details.Name = {DETAILS_NAME, sizeof(DETAILS_NAME) - 1};

    Element& sort = elements[2];
    sort.Id = SORT;
    sort.SemanticRole = Role::Button;
    sort.Placement = details.Placement;
    sort.Placement.OffsetY = header.Height;
    constexpr char SORT_NAME[] = "Sort items";
    sort.Name = {SORT_NAME, sizeof(SORT_NAME) - 1};

    const bool shouldRecover = inoutContext.GetFocused() == DETAILS && details.Visible == false;
    if (inoutContext.TrySetDocument(elements, safeArea, {}) != Status::Ok)
    {
        return false;
    }
    return shouldRecover == false || inoutContext.TryFocus(SORT) == true;
}

struct HeaderScreen final
{
    VirtualList Profile;
    VirtualList Inventory;
    Context Actions;
    ProfileHeader Character{};
    InventoryHeader Items{};

    bool Initialize() noexcept
    {
        return InitializeMenu(Profile) == true && InitializeMenu(Inventory) == true &&
               Actions.TryInitialize(CONTROL_COUNT) == Status::Ok;
    }

    bool Scroll(Event event) noexcept
    {
        const auto contains = [&](Rect bounds) {
            return event.X >= bounds.X && event.Y >= bounds.Y && event.X < bounds.X + bounds.Width &&
                   event.Y < bounds.Y + bounds.Height;
        };
        if (event.Kind != EventKind::Scroll)
        {
            return false;
        }
        const bool isProfile = contains(mProfileArea.Bounds);
        if (isProfile == false && contains(mInventoryArea.Bounds) == false)
        {
            return false;
        }
        VirtualList& list = isProfile == true ? Profile : Inventory;
        list.SetScrollOffset(list.GetScrollOffset() + event.ScrollDelta);
        return true;
    }

    bool Update(Viewport profileArea, Viewport inventoryArea, MotionMode motion) noexcept
    {
        mProfileArea = profileArea;
        mInventoryArea = inventoryArea;
        // Both examples read a snapshot, regardless of input order since the last redraw.
        Character = BindProfile(Profile.GetScrollOffset(), motion);
        Items = BindInventory(Inventory.GetScrollOffset(), motion);
        return updateList(Profile, profileArea, GetProfileHeight(), motion) == true &&
               updateList(Inventory, inventoryArea, Items.Height + BUTTON_HEIGHT + ROW_INSET, motion) == true &&
               PublishInventory(Actions, inventoryArea, Items) == true;
    }

    [[nodiscard]] LUDUS_INLINE float32 GetProfileHeight() const noexcept
    {
        return PORTRAIT_SIZE * Character.PortraitScale + 2 * INSET;
    }

private:
    Viewport mProfileArea{};
    Viewport mInventoryArea{};

    static bool updateList(VirtualList& inoutList, Viewport area, float32 headerHeight, MotionMode motion) noexcept
    {
        VirtualListOptions options;
        options.ViewportWidth = area.Bounds.Width;
        options.ViewportHeight = area.Bounds.Height - headerHeight;
        options.RowGap = ROW_GAP;
        options.Motion = motion;
        return inoutList.TrySetOptions(options) == Status::Ok && inoutList.Update(0) == Status::Ok;
    }
};
} // namespace trials
