#include "representative_menu.hpp"

#include <ludus/ui/virtual_list.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string_view>

namespace
{
using namespace ludus::ui;
using Catch::Approx;
using ludus::foundation::BorrowedView;

constexpr int64 MILLISECOND_NS = 1000000;
constexpr int64 FRAME_16_MS = 16 * MILLISECOND_NS;
constexpr int64 TRANSITION_200_MS = 200 * MILLISECOND_NS;

[[nodiscard]] BorrowedView<const char> MakeText(std::string_view text) noexcept
{
    return {text.data(), text.size()};
}

struct RowSpec final
{
    WidgetId Id = 0;
    float32 Height = 0;
    uint64 TemplateKey = 0;
    uint64 ContentRevision = 1;
};

struct ViewportSize final
{
    float32 Width = 400.0f;
    float32 Height = 240.0f;
};

[[nodiscard]] ListRow MakeRow(RowSpec spec) noexcept
{
    ListRow row;
    row.Id = spec.Id;
    row.Height = spec.Height;
    row.TemplateKey = spec.TemplateKey;
    row.ContentRevision = spec.ContentRevision;
    row.IsEnabled = true;
    row.IsFocusable = true;
    return row;
}

[[nodiscard]] VirtualListOptions MakeDefaultOptions(ViewportSize size = {}) noexcept
{
    VirtualListOptions options;
    options.ViewportWidth = size.Width;
    options.ViewportHeight = size.Height;
    options.OverscanPixels = 0.0f;
    options.RowGap = 4.0f;
    options.FontRevision = 1;
    options.Motion = MotionMode::Standard;
    options.TransitionDurationNanoseconds = 0;
    return options;
}

[[nodiscard]] const VisibleSlot* FindSlotByRowId(std::span<const VisibleSlot> slots, WidgetId id) noexcept
{
    for (const VisibleSlot& slot : slots)
    {
        if (slot.RowId == id)
        {
            return &slot;
        }
    }
    return nullptr;
}
} // namespace

TEST_CASE("VirtualList validates initialization, items, options and preserves state on failure", "[ui][u4]")
{
    VirtualList list;
    Element elementBuffer[4];
    usize written = 0;
    REQUIRE(list.Update(0) == Status::InvalidState);
    REQUIRE(list.PopulateElements(1, elementBuffer, written) == Status::InvalidState);
    REQUIRE(list.TryInitialize({0, 4, 0, 0}) == Status::InvalidDescription);
    REQUIRE(list.TryInitialize({4, 0, 0, 0}) == Status::InvalidDescription);
    REQUIRE(list.TryInitialize({4, 4, 2, 4}) == Status::Ok);
    REQUIRE(list.TryInitialize({4, 4, 2, 4}) == Status::InvalidState);

    const ListRow validRows[] = {MakeRow({10, 32.0f}), MakeRow({20, 48.0f})};
    const ListSection validSections[] = {
        { .Id = 100, .FirstRow = 0, .RowCount = 1, .Label = MakeText("Top") },
        { .Id = 200, .FirstRow = 1, .RowCount = 1, .Label = MakeText("Bottom") },
    };
    REQUIRE(list.TrySetOptions(MakeDefaultOptions()) == Status::Ok);
    REQUIRE(list.TrySetItems(validRows, validSections) == Status::Ok);
    REQUIRE(list.GetRowCount() == 2);
    REQUIRE(list.GetSections().size() == 2);
    REQUIRE(list.Update(0) == Status::Ok);

    // Duplicate row IDs, zero ID, nonfinite height, and overlapping sections must fail atomically.
    const ListRow duplicateRows[] = {MakeRow({10, 32.0f}), MakeRow({10, 32.0f})};
    REQUIRE(list.TrySetItems(duplicateRows, {}) == Status::DuplicateId);
    const ListRow nanRows[] = {MakeRow({10, std::numeric_limits<float32>::quiet_NaN()})};
    REQUIRE(list.TrySetItems(nanRows, {}) == Status::InvalidDescription);
    const ListSection overlappingSections[] = {
        { .Id = 100, .FirstRow = 0, .RowCount = 2, .Label = MakeText("All") },
        { .Id = 200, .FirstRow = 1, .RowCount = 1, .Label = MakeText("Overlap") },
    };
    REQUIRE(list.TrySetItems(validRows, overlappingSections) == Status::InvalidDescription);
    const ListRow tooManyRows[] = {
        MakeRow({1, 20.0f}),
        MakeRow({2, 20.0f}),
        MakeRow({3, 20.0f}),
        MakeRow({4, 20.0f}),
        MakeRow({5, 20.0f}),
    };
    REQUIRE(list.TrySetItems(tooManyRows, {}) == Status::CapacityExceeded);

    // Previous committed state remains intact and queryable.
    REQUIRE(list.GetRowCount() == 2);
    REQUIRE(list.FindRowIndex(20) == 1);
    REQUIRE(list.GetRowOffset(1) == Approx(36.0f));
    REQUIRE(list.GetSections()[1].OffsetY == Approx(36.0f));
}

TEST_CASE("VirtualList virtualizes large variable-height menu and integrates with Context", "[ui][u4]")
{
    constexpr usize TOTAL_ROWS = 1024;
    constexpr usize MAX_SLOTS = 32;
    constexpr usize SECTION_COUNT = 8;
    constexpr usize ROWS_PER_SECTION = TOTAL_ROWS / SECTION_COUNT;

    ListRow rows[TOTAL_ROWS];
    for (usize index = 0; index < TOTAL_ROWS; ++index)
    {
        const float32 variableHeight = 28.0f + static_cast<float32>((index % 5) * 10);
        rows[index] = MakeRow({static_cast<WidgetId>(1000 + index), variableHeight, 1, 1});
    }
    ListSection sections[SECTION_COUNT];
    const std::string_view labels[SECTION_COUNT] = {
        "Audio",
        "Controls",
        "Display",
        "Graphics",
        "HUD",
        "Network",
        "Privacy",
        "System",
    };
    for (usize index = 0; index < SECTION_COUNT; ++index)
    {
        sections[index] =
        {
            .Id = static_cast<WidgetId>(5000 + index),
            .FirstRow = index * ROWS_PER_SECTION,
            .RowCount = ROWS_PER_SECTION,
            .Label = MakeText(labels[index]),
        };
    }

    VirtualList list;
    REQUIRE(list.TryInitialize({TOTAL_ROWS, MAX_SLOTS, SECTION_COUNT, 16}) == Status::Ok);
    REQUIRE(list.TrySetOptions(MakeDefaultOptions({480.0f, 300.0f})) == Status::Ok);
    REQUIRE(list.TrySetItems(rows, sections) == Status::Ok);
    REQUIRE(list.Update(0) == Status::Ok);

    // Only visible viewport slots are materialized, never all 1024 rows.
    const std::span<const VisibleSlot> initialSlots = list.GetVisibleSlots();
    REQUIRE(initialSlots.empty() == false);
    REQUIRE(initialSlots.size() < 16);
    CHECK(initialSlots.front().RowId == 1000);
    CHECK(initialSlots.front().SectionId == 5000);

    // No-op Update skips recomputation and leaves paint revision unchanged.
    const VirtualListRevisions revisionsBeforeSkip = list.GetRevisions();
    REQUIRE(list.Update(FRAME_16_MS) == Status::Ok);
    CHECK(list.GetRevisions().Paint == revisionsBeforeSkip.Paint);
    CHECK(list.GetStats().SkippedUpdates == 1);

    // Populate a Ludus::Ui Context from the virtualized slots and verify routing and Context revision.
    Context context;
    REQUIRE(context.TryInitialize(MAX_SLOTS + 1) == Status::Ok);
    const uint64 contextRevision0 = context.GetRevision();
    Element elements[MAX_SLOTS + 1];
    usize written = 0;
    REQUIRE(list.PopulateElements(1, elements, written) == Status::Ok);
    REQUIRE(context.TrySetDocument({elements, written}, {{0.0f, 0.0f, 480.0f, 300.0f}}) == Status::Ok);
    CHECK(context.GetRevision() == contextRevision0 + 1);

    const VisibleSlot targetSlot = initialSlots[2];
    const float32 hitY = targetSlot.Bounds.Y + targetSlot.Bounds.Height * 0.5f;
    CHECK(context.Route({ .Kind = EventKind::PointerDown, .X = 40.0f, .Y = hitY, .Pointer = 1 }).Consumed == true);
    CHECK(context.Route({ .Kind = EventKind::PointerUp, .X = 40.0f, .Y = hitY, .Pointer = 1 }).Activated ==
          targetSlot.RowId);

    // Scroll to section 4, anchor and focus a row, then resize a row above it.
    const float32 section4Offset = list.GetSections()[4].OffsetY;
    list.SetScrollOffset(section4Offset);
    REQUIRE(list.Update(2 * FRAME_16_MS) == Status::Ok);
    const WidgetId focusedId = list.GetVisibleSlots()[1].RowId;
    REQUIRE(list.TryAnchorRow(focusedId) == true);
    REQUIRE(list.TrySetFocusedRow(focusedId) == true);
    REQUIRE(list.Update(3 * FRAME_16_MS) == Status::Ok);
    const VisibleSlot* beforeResizeOrNull = FindSlotByRowId(list.GetVisibleSlots(), focusedId);
    REQUIRE(beforeResizeOrNull != nullptr);
    const float32 yBefore = beforeResizeOrNull->Bounds.Y;
    const WidgetId sectionBefore = beforeResizeOrNull->SectionId;

    // Grow a row well above the anchored section by +120 px.
    REQUIRE(list.TrySetRowHeight(10, {152.0f, 2}) == Status::Ok);
    REQUIRE(list.Update(4 * FRAME_16_MS) == Status::Ok);
    const VisibleSlot* afterResizeOrNull = FindSlotByRowId(list.GetVisibleSlots(), focusedId);
    REQUIRE(afterResizeOrNull != nullptr);
    CHECK(afterResizeOrNull->Bounds.Y == Approx(yBefore).margin(0.01f));
    CHECK(afterResizeOrNull->SectionId == sectionBefore);
    CHECK(afterResizeOrNull->IsFocused == true);
    CHECK(list.GetAnchoredRow() == focusedId);
    CHECK(list.GetAnchoredSection() == sectionBefore);
    CHECK(list.GetFocusedRow() == focusedId);
}

TEST_CASE("VirtualList shares repeated template layouts only when inputs match (Tang & Linton)", "[ui][u4]")
{
    constexpr uint64 TEMPLATE_KEY = 42;
    const ListRow rows[] = {
        MakeRow({101, 44.0f, TEMPLATE_KEY, 1}),
        MakeRow({102, 44.0f, TEMPLATE_KEY, 1}),
    };

    VirtualList selective;
    VirtualList fullResolve;
    REQUIRE(selective.TryInitialize({2, 4, 0, 8}) == Status::Ok);
    REQUIRE(fullResolve.TryInitialize({2, 4, 0, 8}) == Status::Ok);

    VirtualListOptions selectiveOptions = MakeDefaultOptions({300.0f, 200.0f});
    selectiveOptions.IsSelectiveCacheEnabled = true;
    VirtualListOptions fullOptions = selectiveOptions;
    fullOptions.IsSelectiveCacheEnabled = false;
    REQUIRE(selective.TrySetOptions(selectiveOptions) == Status::Ok);
    REQUIRE(fullResolve.TrySetOptions(fullOptions) == Status::Ok);
    REQUIRE(selective.TrySetItems(rows, {}) == Status::Ok);
    REQUIRE(fullResolve.TrySetItems(rows, {}) == Status::Ok);

    // Distinct available widths: rows must NOT share a cached layout result.
    REQUIRE(selective.TrySetRowAvailableWidth(0, 200.0f) == Status::Ok);
    REQUIRE(selective.TrySetRowAvailableWidth(1, 320.0f) == Status::Ok);
    REQUIRE(fullResolve.TrySetRowAvailableWidth(0, 200.0f) == Status::Ok);
    REQUIRE(fullResolve.TrySetRowAvailableWidth(1, 320.0f) == Status::Ok);
    REQUIRE(selective.Update(0) == Status::Ok);
    REQUIRE(fullResolve.Update(0) == Status::Ok);
    CHECK(selective.GetStats().CacheHits == 0);
    CHECK(selective.GetStats().CacheMisses == 2);
    CHECK(selective.GetVisibleSlots()[0].Bounds.Width == Approx(200.0f));
    CHECK(selective.GetVisibleSlots()[1].Bounds.Width == Approx(320.0f));
    CHECK(selective.GetVisibleSlots()[0].Bounds.Width == Approx(fullResolve.GetVisibleSlots()[0].Bounds.Width));
    CHECK(selective.GetVisibleSlots()[1].Bounds.Width == Approx(fullResolve.GetVisibleSlots()[1].Bounds.Width));

    // Match widths: second instance reuses the first instance's cached layout while keeping distinct identity.
    REQUIRE(selective.TrySetRowAvailableWidth(1, 200.0f) == Status::Ok);
    REQUIRE(selective.Update(FRAME_16_MS) == Status::Ok);
    CHECK(selective.GetVisibleSlots()[0].DidReuseLayout == true);
    CHECK(selective.GetVisibleSlots()[1].DidReuseLayout == true);
    CHECK(selective.GetVisibleSlots()[0].RowId == 101);
    CHECK(selective.GetVisibleSlots()[1].RowId == 102);

    // Change shared font revision: every matching entry must be invalidated and recomputed.
    const uint64 missesBeforeFont = selective.GetStats().CacheMisses;
    selectiveOptions.FontRevision = 2;
    REQUIRE(selective.TrySetOptions(selectiveOptions) == Status::Ok);
    REQUIRE(selective.Update(2 * FRAME_16_MS) == Status::Ok);
    CHECK(selective.GetStats().CacheMisses == missesBeforeFont + 1);
    CHECK(selective.GetVisibleSlots()[0].DidReuseLayout == false);
    CHECK(selective.GetVisibleSlots()[1].DidReuseLayout == true);

    // Change shared content revision on both rows: forces recomputation.
    const uint64 missesBeforeContent = selective.GetStats().CacheMisses;
    REQUIRE(selective.TrySetRowContentRevision(0, 2) == Status::Ok);
    REQUIRE(selective.TrySetRowContentRevision(1, 2) == Status::Ok);
    REQUIRE(selective.Update(3 * FRAME_16_MS) == Status::Ok);
    CHECK(selective.GetStats().CacheMisses == missesBeforeContent + 1);

    // Change only row 0's width: row 1 retains its exact bounds and cache hit.
    REQUIRE(selective.TrySetRowAvailableWidth(0, 160.0f) == Status::Ok);
    REQUIRE(selective.TrySetFocusedRow(102) == true);
    REQUIRE(selective.Update(4 * FRAME_16_MS) == Status::Ok);
    CHECK(selective.GetVisibleSlots()[0].Bounds.Width == Approx(160.0f));
    CHECK(selective.GetVisibleSlots()[1].Bounds.Width == Approx(200.0f));
    CHECK(selective.GetVisibleSlots()[1].DidReuseLayout == true);
    CHECK(selective.GetVisibleSlots()[1].IsFocused == true);
}

TEST_CASE("VirtualList delayed redraw lands cleanly and never leaks recycled row transition (Hudson & Stasko)",
          "[ui][u4]")
{
    constexpr usize ROW_COUNT = 20;
    ListRow rows[ROW_COUNT];
    for (usize index = 0; index < ROW_COUNT; ++index)
    {
        rows[index] = MakeRow({static_cast<WidgetId>(300 + index), 40.0f, 1, 1});
    }

    VirtualList regular;
    VirtualList delayed;
    REQUIRE(regular.TryInitialize({ROW_COUNT, 10, 0, 4}) == Status::Ok);
    REQUIRE(delayed.TryInitialize({ROW_COUNT, 10, 0, 4}) == Status::Ok);

    VirtualListOptions options = MakeDefaultOptions({360.0f, 160.0f});
    options.TransitionDurationNanoseconds = TRANSITION_200_MS;
    REQUIRE(regular.TrySetOptions(options) == Status::Ok);
    REQUIRE(delayed.TrySetOptions(options) == Status::Ok);
    REQUIRE(regular.TrySetItems(rows, {}) == Status::Ok);
    REQUIRE(delayed.TrySetItems(rows, {}) == Status::Ok);
    REQUIRE(regular.TrySetFocusedRow(302) == true);
    REQUIRE(delayed.TrySetFocusedRow(302) == true);
    REQUIRE(regular.Update(0) == Status::Ok);
    REQUIRE(delayed.Update(0) == Status::Ok);

    // Resize row 0 so surviving row 1 shifts downward over 200 ms.
    REQUIRE(regular.TrySetRowHeight(0, {80.0f, 2}) == Status::Ok);
    REQUIRE(delayed.TrySetRowHeight(0, {80.0f, 2}) == Status::Ok);
    REQUIRE(regular.Update(0) == Status::Ok);
    REQUIRE(delayed.Update(0) == Status::Ok);

    // Sample surviving row 1 at midpoint (100 ms) on both regular and delayed schedules.
    REQUIRE(regular.Update(50 * MILLISECOND_NS) == Status::Ok);
    REQUIRE(regular.Update(100 * MILLISECOND_NS) == Status::Ok);
    REQUIRE(delayed.Update(100 * MILLISECOND_NS) == Status::Ok);
    const VisibleSlot* regularRow1OrNull = FindSlotByRowId(regular.GetVisibleSlots(), 301);
    const VisibleSlot* delayedRow1OrNull = FindSlotByRowId(delayed.GetVisibleSlots(), 301);
    REQUIRE(regularRow1OrNull != nullptr);
    REQUIRE(delayedRow1OrNull != nullptr);
    CHECK(regularRow1OrNull->IsAnimating == true);
    CHECK(delayedRow1OrNull->IsAnimating == true);
    CHECK(regularRow1OrNull->Bounds.Y == Approx(delayedRow1OrNull->Bounds.Y).margin(0.001f));

    // Delayed redraw spans past the endpoint while scrolling far enough to recycle all animated slots.
    delayed.SetScrollOffset(480.0f);
    REQUIRE(delayed.Update(350 * MILLISECOND_NS) == Status::Ok);
    for (const VisibleSlot& slot : delayed.GetVisibleSlots())
    {
        CHECK(slot.RowId >= 310);
        CHECK(slot.IsAnimating == false);
        CHECK(slot.Bounds.Y == Approx(slot.TargetBounds.Y));
        CHECK(slot.Bounds.Height == Approx(slot.TargetBounds.Height));
    }
    CHECK(delayed.GetStats().DiscardedAnimations > 0);
    // Focus remains bound to original action ID 302 under identity-based focus policy.
    CHECK(delayed.GetFocusedRow() == 302);

    // Regular schedule reaches endpoint at 200 ms and presents exact resting geometry.
    REQUIRE(regular.Update(200 * MILLISECOND_NS) == Status::Ok);
    const VisibleSlot* landedRow1OrNull = FindSlotByRowId(regular.GetVisibleSlots(), 301);
    REQUIRE(landedRow1OrNull != nullptr);
    CHECK(landedRow1OrNull->IsAnimating == false);
    CHECK(landedRow1OrNull->Bounds.Y == Approx(landedRow1OrNull->TargetBounds.Y));
    CHECK(regular.GetStats().CompletedAnimations > 0);

    // Reduced motion snaps immediately on the very next update.
    options.Motion = MotionMode::Reduced;
    REQUIRE(regular.TrySetOptions(options) == Status::Ok);
    REQUIRE(regular.TrySetRowHeight(0, {120.0f, 3}) == Status::Ok);
    REQUIRE(regular.Update(216 * MILLISECOND_NS) == Status::Ok);
    const VisibleSlot* reducedRow1OrNull = FindSlotByRowId(regular.GetVisibleSlots(), 301);
    REQUIRE(reducedRow1OrNull != nullptr);
    CHECK(reducedRow1OrNull->IsAnimating == false);
    CHECK(reducedRow1OrNull->Bounds.Y == Approx(reducedRow1OrNull->TargetBounds.Y));
}

TEST_CASE("VirtualList traces wheel conversion, clamping, burst, pause and reversal (Quinn et al.)", "[ui][u4]")
{
    constexpr usize ROW_COUNT = 40;
    ListRow rows[ROW_COUNT];
    for (usize index = 0; index < ROW_COUNT; ++index)
    {
        rows[index] = MakeRow({static_cast<WidgetId>(1 + index), 40.0f});
    }

    VirtualList list;
    REQUIRE(list.TryInitialize({ROW_COUNT, 12, 0, 0}) == Status::Ok);
    REQUIRE(list.TrySetOptions(MakeDefaultOptions({320.0f, 256.0f})) == Status::Ok);
    REQUIRE(list.TrySetItems(rows, {}) == Status::Ok);

    // Verify documented browser conversion: pixel=1, line=16, page=viewportHeight (256).
    CHECK(ConvertWheelDeltaToCssPixels(256.0, WheelDeltaMode::Pixels, 256.0) == Approx(256.0));
    CHECK(ConvertWheelDeltaToCssPixels(16.0, WheelDeltaMode::Lines, 256.0) == Approx(256.0));
    CHECK(ConvertWheelDeltaToCssPixels(1.0, WheelDeltaMode::Pages, 256.0) == Approx(256.0));
    CHECK(ConvertWheelDeltaToCssPixels(std::numeric_limits<float64>::quiet_NaN(), WheelDeltaMode::Pixels, 256.0) ==
          0.0);

    WheelTraceEntry trace{};
    CHECK(list.ApplyWheelScroll(1000, 128.0, WheelDeltaMode::Pixels, 1, &trace) == Approx(128.0f));
    CHECK(trace.CssPixels == Approx(128.0));
    CHECK(trace.WasClamped == false);

    CHECK(list.ApplyWheelScroll(2000, 8.0, WheelDeltaMode::Lines, 2, &trace) == Approx(256.0f));
    CHECK(trace.CssPixels == Approx(128.0));
    CHECK(trace.WasClamped == false);

    CHECK(list.ApplyWheelScroll(3000, 1.0, WheelDeltaMode::Pages, 3, &trace) == Approx(512.0f));
    CHECK(trace.CssPixels == Approx(256.0));
    CHECK(trace.WasClamped == false);

    // Burst, pause, reversal and boundary clamping.
    for (uint64 frame = 4; frame < 10; ++frame)
    {
        static_cast<void>(
            list.ApplyWheelScroll(static_cast<int64>(frame * 1000), 250.0, WheelDeltaMode::Pixels, frame, &trace));
    }
    CHECK(list.GetScrollOffset() == Approx(list.GetScrollMaximum()));
    CHECK(trace.WasClamped == true);

    // Reversal moves cleanly back upward.
    CHECK(list.ApplyWheelScroll(20000, -100.0, WheelDeltaMode::Pixels, 10, &trace) ==
          Approx(list.GetScrollMaximum() - 100.0f));
    CHECK(trace.WasClamped == false);
}

TEST_CASE("VirtualList opt-in section slowdown and overview preserve identity and reduced motion", "[ui][u4]")
{
    constexpr usize ROW_COUNT = 100;
    ListRow rows[ROW_COUNT];
    for (usize index = 0; index < ROW_COUNT; ++index)
    {
        rows[index] = MakeRow({static_cast<WidgetId>(10 + index), 40.0f});
    }
    const ListSection sections[] = {
        { .Id = 1, .FirstRow = 0, .RowCount = 25, .Label = MakeText("General") },
        { .Id = 2, .FirstRow = 25, .RowCount = 25, .Label = MakeText("Audio") },
        { .Id = 3, .FirstRow = 50, .RowCount = 25, .Label = MakeText("Video") },
        { .Id = 4, .FirstRow = 75, .RowCount = 25, .Label = MakeText("Input") },
    };

    VirtualList baseline;
    VirtualList slowdown;
    REQUIRE(baseline.TryInitialize({ROW_COUNT, 12, 4, 0}) == Status::Ok);
    REQUIRE(slowdown.TryInitialize({ROW_COUNT, 12, 4, 0}) == Status::Ok);

    VirtualListOptions baseOptions = MakeDefaultOptions({400.0f, 240.0f});
    baseOptions.RowGap = 0.0f;
    VirtualListOptions slowOptions = baseOptions;
    slowOptions.Slowdown = BoundarySlowdownMode::OptInSectionSlowdown;
    slowOptions.SlowdownRadiusPixels = 100.0;
    slowOptions.SlowdownFactor = 0.4;
    slowOptions.SlowdownBypassSpeed = 1800.0;
    slowOptions.Overview = OverviewMode::OptInFastTraversal;
    slowOptions.OverviewEnterSpeed = 1200.0;
    slowOptions.OverviewExitSpeed = 400.0;

    REQUIRE(baseline.TrySetOptions(baseOptions) == Status::Ok);
    REQUIRE(slowdown.TrySetOptions(slowOptions) == Status::Ok);
    REQUIRE(baseline.TrySetItems(rows, sections) == Status::Ok);
    REQUIRE(slowdown.TrySetItems(rows, sections) == Status::Ok);
    REQUIRE(slowdown.TrySetFocusedRow(15) == true);

    // Near section boundary (offset 1000) below bypass speed: opt-in slowdown trims displacement.
    baseline.SetScrollOffset(960.0f);
    slowdown.SetScrollOffset(960.0f);
    baseline.SetKineticVelocity(600.0);
    slowdown.SetKineticVelocity(600.0);
    const float32 baseAfter = baseline.StepKineticScroll(0.05);
    const float32 slowAfter = slowdown.StepKineticScroll(0.05);
    CHECK(slowAfter < baseAfter);
    CHECK(slowdown.GetStats().SectionSlowdownSteps == 1);

    // Fast traversal above bypass speed passes through unimpeded and activates overview without losing focus.
    slowdown.SetScrollOffset(960.0f);
    slowdown.SetKineticVelocity(2500.0);
    const uint64 slowdownStepsBefore = slowdown.GetStats().SectionSlowdownSteps;
    static_cast<void>(slowdown.StepKineticScroll(0.05));
    CHECK(slowdown.GetStats().SectionSlowdownSteps == slowdownStepsBefore);
    CHECK(slowdown.GetOverviewState().IsActive == true);
    CHECK(slowdown.GetOverviewState().FocusedRowId == 15);

    // Slowing down restores normal view around the anchored identity.
    slowdown.SetKineticVelocity(100.0);
    static_cast<void>(slowdown.StepKineticScroll(0.05));
    CHECK(slowdown.GetOverviewState().IsActive == false);
    CHECK(slowdown.GetFocusedRow() == 15);

    // Reduced motion disables both kinetic coasting and overview activation.
    slowOptions.Motion = MotionMode::Reduced;
    REQUIRE(slowdown.TrySetOptions(slowOptions) == Status::Ok);
    slowdown.SetKineticVelocity(2500.0);
    CHECK(slowdown.GetKineticVelocity() == 0.0);
    CHECK(slowdown.GetOverviewState().IsActive == false);
}

TEST_CASE("VirtualList repeated vs unique cache bounds stay enforced under scroll replay (Calder & Linton)", "[ui][u4]")
{
    constexpr usize ROW_COUNT = 200;
    constexpr usize CACHE_CAP = 8;
    ListRow repeatedRows[ROW_COUNT];
    ListRow uniqueRows[ROW_COUNT];
    for (usize index = 0; index < ROW_COUNT; ++index)
    {
        repeatedRows[index] = MakeRow({static_cast<WidgetId>(1 + index), 32.0f, 1, 1 + (index % 4)});
        uniqueRows[index] = MakeRow({static_cast<WidgetId>(1 + index), 32.0f, 1, 1 + index});
    }

    VirtualList repeated;
    VirtualList unique;
    REQUIRE(repeated.TryInitialize({ROW_COUNT, 12, 0, CACHE_CAP}) == Status::Ok);
    REQUIRE(unique.TryInitialize({ROW_COUNT, 12, 0, CACHE_CAP}) == Status::Ok);
    REQUIRE(repeated.TrySetOptions(MakeDefaultOptions({360.0f, 240.0f})) == Status::Ok);
    REQUIRE(unique.TrySetOptions(MakeDefaultOptions({360.0f, 240.0f})) == Status::Ok);
    REQUIRE(repeated.TrySetItems(repeatedRows, {}) == Status::Ok);
    REQUIRE(unique.TrySetItems(uniqueRows, {}) == Status::Ok);
    REQUIRE(repeated.TrySetFocusedRow(5) == true);
    REQUIRE(unique.TrySetFocusedRow(5) == true);

    // Cold render + two long scroll replays + return to start.
    int64 timestamp = 0;
    for (usize pass = 0; pass < 2; ++pass)
    {
        const usize stepCount = static_cast<usize>(repeated.GetScrollMaximum() / 240.0f) + 1;
        for (usize step = 0; step < stepCount; ++step)
        {
            const float32 offset = static_cast<float32>(step) * 240.0f;
            repeated.SetScrollOffset(offset);
            unique.SetScrollOffset(offset);
            REQUIRE(repeated.Update(timestamp) == Status::Ok);
            REQUIRE(unique.Update(timestamp) == Status::Ok);
            timestamp += FRAME_16_MS;
        }
    }
    repeated.SetScrollOffset(0.0f);
    unique.SetScrollOffset(0.0f);
    REQUIRE(repeated.Update(timestamp) == Status::Ok);
    REQUIRE(unique.Update(timestamp) == Status::Ok);

    const VirtualListMemory repeatedMemory = repeated.GetMemoryReport();
    const VirtualListMemory uniqueMemory = unique.GetMemoryReport();
    CHECK(repeatedMemory.SharedCacheEntries <= CACHE_CAP);
    CHECK(uniqueMemory.SharedCacheEntries <= CACHE_CAP);
    CHECK(repeated.GetStats().CacheHits > unique.GetStats().CacheHits);
    CHECK(unique.GetStats().CacheEvictions > 0);
    CHECK(repeated.GetFocusedRow() == 5);
    CHECK(unique.GetFocusedRow() == 5);
    CHECK(FindSlotByRowId(repeated.GetVisibleSlots(), 5) != nullptr);
    CHECK(FindSlotByRowId(unique.GetVisibleSlots(), 5) != nullptr);
}

TEST_CASE("U4 scrolling fixture preserves each row height when layouts are reused", "[ui][u4]")
{
    using namespace ludus::ui::fixture;
    VirtualList list;
    MenuRows rows;
    MenuSections sections;
    FillRepresentativeMenu(rows, sections, true);
    REQUIRE(list.TryInitialize({TOTAL_ROWS, MAX_SLOTS, SECTION_COUNT, CACHE_ENTRIES}) == Status::Ok);
    VirtualListOptions options;
    options.ViewportWidth = VIEWPORT_WIDTH;
    options.ViewportHeight = VIEWPORT_HEIGHT;
    options.RowGap = ROW_GAP;
    REQUIRE(list.TrySetOptions(options) == Status::Ok);
    REQUIRE(list.TrySetItems(rows, sections) == Status::Ok);
    usize nextRow = 0;
    while (nextRow < TOTAL_ROWS)
    {
        list.SetScrollOffset(list.GetRowOffset(nextRow));
        REQUIRE(list.Update(static_cast<int64>(nextRow) * FRAME_16_MS) == Status::Ok);
        const usize firstRow = nextRow;
        for (const VisibleSlot& slot : list.GetVisibleSlots())
        {
            REQUIRE(slot.Bounds.Height == rows[slot.RowIndex].Height);
            if (slot.RowIndex == nextRow)
            {
                ++nextRow;
            }
        }
        REQUIRE(nextRow > firstRow);
    }
    CHECK(list.GetStats().CacheHits > 0);
}
