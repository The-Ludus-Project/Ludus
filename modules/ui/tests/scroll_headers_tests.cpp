#include "scroll_headers.hpp"

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace
{
using namespace trials;
using ludus::foundation::StaticArray;

constexpr Viewport PROFILE_AREA{{12, 24, 360, 480}};
constexpr Viewport INVENTORY_AREA{{392, 24, 360, 480}};
constexpr Viewport LANDSCAPE{{32, 16, 600, 280}};

void CheckProfile(ProfileHeader header, float32 progress)
{
    CHECK(header.Progress == progress);
    CHECK(header.PortraitScale == 1 - progress * 0.5f);
    CHECK(header.NameOpacity == progress);
}

void CheckInventory(InventoryHeader header, float32 progress)
{
    CHECK(header.Progress == progress);
    CHECK(header.Height == 128 - 64 * progress);
    CHECK(header.SummaryOpacity == 1 - progress);
}

struct ExpectedProgress final
{
    float32 Profile;
    float32 Inventory;
};

void CheckFrame(HeaderScreen& inoutScreen, ExpectedProgress expected)
{
    const float32 first = inoutScreen.Profile.GetScrollOffset();
    const float32 second = inoutScreen.Inventory.GetScrollOffset();
    REQUIRE(inoutScreen.Update(PROFILE_AREA, INVENTORY_AREA, MotionMode::Standard) == true);
    CHECK(inoutScreen.Profile.GetScrollOffset() == first);
    CHECK(inoutScreen.Inventory.GetScrollOffset() == second);
    CheckProfile(inoutScreen.Character, expected.Profile);
    CheckInventory(inoutScreen.Items, expected.Inventory);
}

WidgetId Click(Context& inoutActions, float32 x, float32 y)
{
    REQUIRE(inoutActions.Route({EventKind::PointerDown, x, y, 1}).Consumed == true);
    return inoutActions.Route({EventKind::PointerUp, x, y, 1}).Activated;
}
} // namespace

TEST_CASE("Scroll progress clamps and ignores invalid samples without mutating the list", "[ui][u4]")
{
    constexpr float32 MAXIMUM = std::numeric_limits<float32>::max();
    constexpr float32 INFINITY_VALUE = std::numeric_limits<float32>::infinity();
    constexpr ScrollTransition EXTREMES{-MAXIMUM, MAXIMUM};
    CHECK(EXTREMES.ComputeProgress(0) == 0.5f);
    CHECK(PROFILE_RANGE.ComputeProgress(-1) == 0);
    CHECK(PROFILE_RANGE.ComputeProgress(INFINITY_VALUE) == 0);
    CHECK(PROFILE_RANGE.ComputeProgress(std::numeric_limits<float32>::quiet_NaN()) == 0);
    CHECK((ScrollTransition{1, 1}.ComputeProgress(2) == 0));
    CHECK((ScrollTransition{2, 1}.ComputeProgress(2) == 0));
    CHECK((ScrollTransition{-INFINITY_VALUE, 1}.ComputeProgress(0) == 0));
    CHECK((ScrollTransition{0, INFINITY_VALUE}.ComputeProgress(1) == 0));

    VirtualList list;
    REQUIRE(InitializeMenu(list) == true);
    VirtualListOptions options;
    options.ViewportWidth = VIEWPORT_WIDTH;
    options.ViewportHeight = VIEWPORT_HEIGHT;
    REQUIRE(list.TrySetOptions(options) == Status::Ok);
    list.SetScrollOffset(50);
    REQUIRE(list.Update(0) == Status::Ok);
    const uint64 revision = list.GetRevisions().Layout;
    REQUIRE(list.GetVisibleSlots().empty() == false);
    const float32 y = list.GetVisibleSlots().front().Bounds.Y;
    CheckProfile(BindProfile(list.GetScrollOffset(), MotionMode::Standard), 0.5f);
    REQUIRE(list.Update(1) == Status::Ok);
    CHECK(list.GetRevisions().Layout == revision);
    CHECK(list.GetScrollOffset() == 50);
    CHECK(list.GetVisibleSlots().front().Bounds.Y == y);
}

TEST_CASE("Two headers sample one list forward and backward including skipped redraws", "[ui][u4]")
{
    struct Step final
    {
        float32 Offset;
        float32 Profile;
        float32 Inventory;
    };
    constexpr usize STEP_COUNT = 8;
    constexpr StaticArray<Step, STEP_COUNT> STEPS{Step{0, 0, 0},
                                                  Step{25, 0.25f, 0},
                                                  Step{50, 0.5f, 0},
                                                  Step{75, 0.75f, 0.125f},
                                                  Step{100, 1, 0.25f},
                                                  Step{150, 1, 0.5f},
                                                  Step{250, 1, 1},
                                                  Step{275, 1, 1}};
    VirtualList shared;
    REQUIRE(InitializeMenu(shared) == true);
    const auto sample = [&](Step step) {
        shared.SetScrollOffset(step.Offset);
        const float32 offset = shared.GetScrollOffset();
        CheckProfile(BindProfile(offset, MotionMode::Standard), step.Profile);
        CheckInventory(BindInventory(offset, MotionMode::Standard), step.Inventory);
    };
    for (const Step& step : STEPS)
    {
        sample(step);
    }
    for (usize index = STEP_COUNT; index > 0; --index)
    {
        sample(STEPS[index - 1]);
    }
    shared.SetScrollOffset(275);
    shared.SetScrollOffset(0);
    sample(STEPS[3]);
}

TEST_CASE("Independent U4 header panels preserve offsets and bindings across update orders", "[ui][u4]")
{
    HeaderScreen screen;
    REQUIRE(screen.Initialize() == true);
    screen.Profile.SetScrollOffset(25);
    screen.Inventory.SetScrollOffset(150);
    CheckFrame(screen, {0.25f, 0.5f});
    const auto scroll = [&](Viewport area, float32 delta) {
        Event event{EventKind::Scroll, area.Bounds.X + INSET, area.Bounds.Y + INSET};
        event.ScrollDelta = delta;
        REQUIRE(screen.Scroll(event) == true);
    };
    CHECK(screen.Scroll({EventKind::Scroll, 0, 0}) == false);
    scroll(PROFILE_AREA, 50);
    CheckFrame(screen, {0.75f, 0.5f});
    CHECK(screen.Inventory.GetScrollOffset() == 150);
    scroll(PROFILE_AREA, -50);
    CheckFrame(screen, {0.25f, 0.5f});
    scroll(INVENTORY_AREA, 100);
    CheckFrame(screen, {0.25f, 1});
    CHECK(screen.Profile.GetScrollOffset() == 25);
    scroll(INVENTORY_AREA, -100);
    CheckFrame(screen, {0.25f, 0.5f});
    scroll(PROFILE_AREA, 50);
    scroll(INVENTORY_AREA, -50);
    CheckFrame(screen, {0.75f, 0.25f});
    screen.Profile.SetScrollOffset(25);
    screen.Inventory.SetScrollOffset(150);
    CheckFrame(screen, {0.25f, 0.5f});
    scroll(INVENTORY_AREA, -50);
    scroll(PROFILE_AREA, 50);
    CheckFrame(screen, {0.75f, 0.25f});
    screen.Profile.SetScrollOffset(275);
    screen.Inventory.SetScrollOffset(275);
    CheckFrame(screen, {1, 1});
    screen.Profile.SetScrollOffset(0);
    screen.Inventory.SetScrollOffset(0);
    CheckFrame(screen, {0, 0});
}

TEST_CASE("Inventory clips hits to its safe area and consumes a disappearing press", "[ui][u4]")
{
    HeaderScreen screen;
    REQUIRE(screen.Initialize() == true);
    Context& actions = screen.Actions;
    for (const MotionMode motion : {MotionMode::Standard, MotionMode::Reduced})
    {
        for (const Viewport& area : {INVENTORY_AREA, LANDSCAPE})
        {
            const float32 x = area.Bounds.X + area.Bounds.Width - INSET - BUTTON_WIDTH * 0.5f;
            const float32 y = area.Bounds.Y + COMPACT_HEIGHT;
            const auto show = [&](float32 offset) {
                screen.Inventory.SetScrollOffset(offset);
                REQUIRE(screen.Update(PROFILE_AREA, area, motion) == true);
            };
            show(0);
            CHECK(Click(actions, x, y + 1) == DETAILS);
            CHECK(actions.Route({EventKind::PointerDown, area.Bounds.X + area.Bounds.Width, y, 1}).Consumed == false);
            show(150);
            CHECK(Click(actions, x, y + 1) == DETAILS);
            const WidgetId lowerTarget = motion == MotionMode::Reduced ? DETAILS : SORT;
            CHECK(Click(actions, x, y + BUTTON_HEIGHT - 1) == lowerTarget);
            show(275);
            CHECK(Click(actions, x, y + 1) == SORT);
            show(150);
            CHECK(Click(actions, x, y + BUTTON_HEIGHT - 1) == lowerTarget);
            show(0);
            REQUIRE(actions.Route({EventKind::PointerDown, x, y + 1, 1}).Consumed == true);
            REQUIRE(actions.GetHeld() == DETAILS);
            show(275);
            CHECK(actions.GetHeld() == 0);
            const InputResult release = actions.Route({EventKind::PointerUp, x, y + 1, 1});
            CHECK(release.Consumed == true);
            CHECK(release.Activated == 0);
            CHECK(Click(actions, x, y + 1) == SORT);
        }
    }
}

TEST_CASE("Inventory recovers keyboard and directional focus without stealing it on return", "[ui][u4]")
{
    HeaderScreen screen;
    REQUIRE(screen.Initialize() == true);
    Context& actions = screen.Actions;
    for (const MotionMode motion : {MotionMode::Standard, MotionMode::Reduced})
    {
        for (const EventKind next : {EventKind::FocusNext, EventKind::FocusUp})
        {
            const auto show = [&](float32 offset) {
                screen.Inventory.SetScrollOffset(offset);
                screen.Profile.SetScrollOffset(offset);
                REQUIRE(screen.Update(PROFILE_AREA, INVENTORY_AREA, motion) == true);
            };
            show(50);
            if (motion == MotionMode::Reduced)
            {
                CHECK(screen.Character.Progress == 0.5f);
                CHECK(screen.Character.NameOpacity == 1);
                CHECK(screen.Character.PortraitScale == 0.5f);
            }
            show(150);
            if (motion == MotionMode::Reduced)
            {
                CHECK(screen.Items.SummaryOpacity == 1);
                CHECK(screen.Items.Height == 128);
                CHECK(screen.Character.NameOpacity == 1);
                CHECK(screen.Character.PortraitScale == 0.5f);
            }
            REQUIRE(actions.TryFocus(SORT) == true);
            REQUIRE(actions.Route({next}).Focused == DETAILS);
            show(250);
            CHECK(screen.Items.SummaryOpacity == 0);
            CHECK(screen.Items.Height == COMPACT_HEIGHT);
            CHECK(actions.GetFocused() == SORT);
            CHECK(actions.TryFocus(DETAILS) == false);
            CHECK(actions.Route({next}).Focused == SORT);
            CHECK(actions.Route({EventKind::Activate}).Activated == SORT);
            show(0);
            CHECK(actions.GetFocused() == SORT);
            CHECK(actions.Route({next}).Focused == DETAILS);
            REQUIRE(actions.TryFocus(SORT) == true);
            show(275);
            CHECK(actions.GetFocused() == SORT);
        }
    }
}
