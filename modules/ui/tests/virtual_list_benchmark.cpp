// Standalone CPU benchmark for U4 virtualized lists, selective caching, wheel conversion,
// kinetic slowdown, and repeated-vs-unique memory accounting.
// Real device GPU/trackpad/player observations remain separate from these host timings.
#include <ludus/foundation/time/time.hpp>
#include <ludus/ui/context.h>
#include <ludus/ui/virtual_list.hpp>

#include <algorithm>
#include <cstdio>
#include <span>

namespace timing = ludus::foundation::time;
using namespace ludus::ui;

namespace
{
constexpr usize TOTAL_ROWS = 1024;
constexpr usize MAX_SLOTS = 32;
constexpr usize SECTION_COUNT = 8;
constexpr usize ROWS_PER_SECTION = TOTAL_ROWS / SECTION_COUNT;
constexpr usize WARMUP_ITERATIONS = 100;
constexpr usize SAMPLE_COUNT = 2000;
constexpr float32 VIEWPORT_WIDTH = 480.0f;
constexpr float32 VIEWPORT_HEIGHT = 360.0f;

float64 ElapsedMicroseconds(timing::Timestamp start) noexcept
{
    return static_cast<float64>(timing::Now().Nanoseconds - start.Nanoseconds) /
           static_cast<float64>(timing::NANOSECONDS_PER_MICROSECOND);
}

void PrintPercentiles(const char* label, float64* samples, usize count) noexcept
{
    std::sort(samples, samples + count);
    std::printf("%s: median %.2f us, p95 %.2f us\n", label, samples[count / 2], samples[(count * 95) / 100]);
}

void FillRepresentativeMenu(ListRow* rows, ListSection* sections, bool isRepeatedTemplate) noexcept
{
    static const char* const labels[SECTION_COUNT] = {
        "Audio",
        "Controls",
        "Display",
        "Graphics",
        "HUD",
        "Network",
        "Privacy",
        "System",
    };
    for (usize index = 0; index < TOTAL_ROWS; ++index)
    {
        rows[index] = {};
        rows[index].Id = static_cast<WidgetId>(1000 + index);
        rows[index].Height = 28.0f + static_cast<float32>((index % 5) * 10);
        rows[index].TemplateKey = 1;
        rows[index].ContentRevision = isRepeatedTemplate == true ? 1 + (index % 4) : 1 + index;
        rows[index].IsEnabled = true;
        rows[index].IsFocusable = true;
    }
    for (usize index = 0; index < SECTION_COUNT; ++index)
    {
        usize length = 0;
        while (labels[index][length] != '\0')
        {
            ++length;
        }
        sections[index] =
        {
            .Id = static_cast<WidgetId>(5000 + index),
            .FirstRow = index * ROWS_PER_SECTION,
            .RowCount = ROWS_PER_SECTION,
            .Label = {labels[index], length},
        };
    }
}
} // namespace

int main()
{
    ListRow repeatedRows[TOTAL_ROWS];
    ListRow uniqueRows[TOTAL_ROWS];
    ListSection sections[SECTION_COUNT];
    FillRepresentativeMenu(repeatedRows, sections, true);
    FillRepresentativeMenu(uniqueRows, sections, false);

    float64 samples[SAMPLE_COUNT];

    // 1. Baseline: full 1024-row Context resolve + 4 routed events.
    Context fullContext;
    if (fullContext.TryInitialize(TOTAL_ROWS) != Status::Ok)
    {
        return 1;
    }
    Element fullElements[TOTAL_ROWS];
    for (usize index = 0; index < TOTAL_ROWS; ++index)
    {
        Element element;
        element.Id = repeatedRows[index].Id;
        element.Placement.Width = {VIEWPORT_WIDTH, Unit::Pixels};
        element.Placement.Height = {repeatedRows[index].Height, Unit::Pixels};
        element.Placement.OffsetY = static_cast<float32>(index * 48);
        element.Fill = {0.1f, 0.2f, 0.3f, 1.0f};
        element.SemanticRole = Role::Button;
        fullElements[index] = element;
    }
    for (usize iteration = 0; iteration < WARMUP_ITERATIONS + SAMPLE_COUNT; ++iteration)
    {
        const timing::Timestamp start = timing::Now();
        if (fullContext.TrySetDocument(fullElements, {{0.0f, 0.0f, VIEWPORT_WIDTH, VIEWPORT_HEIGHT}}) != Status::Ok)
        {
            return 2;
        }
        static_cast<void>(fullContext.Route({EventKind::FocusNext}));
        static_cast<void>(fullContext.Route({EventKind::Activate}));
        static_cast<void>(fullContext.Route({EventKind::PointerDown, 40.0f, 16.0f}));
        static_cast<void>(fullContext.Route({EventKind::PointerUp, 40.0f, 16.0f}));
        if (iteration >= WARMUP_ITERATIONS)
        {
            samples[iteration - WARMUP_ITERATIONS] = ElapsedMicroseconds(start);
        }
    }
    PrintPercentiles("Full 1024-row Context", samples, SAMPLE_COUNT);
    std::printf("  Full Element array bytes: %zu (before Context double-buffer)\n", sizeof(fullElements));

    // 2. Virtualized 1024-row list + Context (only visible slots).
    VirtualList virtualList;
    Context virtualContext;
    if (virtualList.TryInitialize({TOTAL_ROWS, MAX_SLOTS, SECTION_COUNT, 32}) != Status::Ok ||
        virtualContext.TryInitialize(MAX_SLOTS + 1) != Status::Ok)
    {
        return 3;
    }
    VirtualListOptions options;
    options.ViewportWidth = VIEWPORT_WIDTH;
    options.ViewportHeight = VIEWPORT_HEIGHT;
    options.RowGap = 4.0f;
    options.IsSelectiveCacheEnabled = true;
    if (virtualList.TrySetOptions(options) != Status::Ok ||
        virtualList.TrySetItems(repeatedRows, sections) != Status::Ok)
    {
        return 4;
    }
    Element visibleElements[MAX_SLOTS + 1];
    usize written = 0;
    const float32 maxScroll = virtualList.GetScrollMaximum();
    for (usize iteration = 0; iteration < WARMUP_ITERATIONS + SAMPLE_COUNT; ++iteration)
    {
        const timing::Timestamp start = timing::Now();
        const float32 offset = static_cast<float32>((iteration * 37) % static_cast<usize>(maxScroll));
        virtualList.SetScrollOffset(offset);
        if (virtualList.Update(static_cast<int64>(iteration * 16000000)) != Status::Ok ||
            virtualList.PopulateElements(1, visibleElements, written) != Status::Ok ||
            virtualContext.TrySetDocument({visibleElements, written},
                                          {{0.0f, 0.0f, VIEWPORT_WIDTH, VIEWPORT_HEIGHT}}) != Status::Ok)
        {
            return 5;
        }
        static_cast<void>(virtualContext.Route({EventKind::FocusNext}));
        static_cast<void>(virtualContext.Route({EventKind::Activate}));
        static_cast<void>(virtualContext.Route({EventKind::PointerDown, 40.0f, 16.0f}));
        static_cast<void>(virtualContext.Route({EventKind::PointerUp, 40.0f, 16.0f}));
        if (iteration >= WARMUP_ITERATIONS)
        {
            samples[iteration - WARMUP_ITERATIONS] = ElapsedMicroseconds(start);
        }
    }
    PrintPercentiles("Virtualized 1024-row + Context", samples, SAMPLE_COUNT);
    const VirtualListMemory repeatedMem = virtualList.GetMemoryReport();
    const VirtualListStats repeatedStats = virtualList.GetStats();
    std::printf(
        "  Repeated memory: total=%zu B (sharedCache=%zu B [%zu/%zu], perRow=%zu B, slots=%zu B, sections=%zu B)\n",
        repeatedMem.TotalRetainedBytes,
        repeatedMem.SharedCacheBytes,
        repeatedMem.SharedCacheEntries,
        repeatedMem.SharedCacheCapacity,
        repeatedMem.PerRowStateBytes,
        repeatedMem.VisibleSlotBytes,
        repeatedMem.SectionMetadataBytes);
    std::printf("  Repeated stats: hits=%llu misses=%llu evictions=%llu recycled=%llu reused=%llu evals=%llu\n",
                static_cast<unsigned long long>(repeatedStats.CacheHits),
                static_cast<unsigned long long>(repeatedStats.CacheMisses),
                static_cast<unsigned long long>(repeatedStats.CacheEvictions),
                static_cast<unsigned long long>(repeatedStats.RecycledSlots),
                static_cast<unsigned long long>(repeatedStats.ReusedSlots),
                static_cast<unsigned long long>(repeatedStats.LayoutEvaluations));

    // 3. No-op frame update (explicit dirty revisions skip layout).
    virtualList.SetScrollOffset(0.0f);
    static_cast<void>(virtualList.Update(0));
    for (usize iteration = 0; iteration < WARMUP_ITERATIONS + SAMPLE_COUNT; ++iteration)
    {
        const timing::Timestamp start = timing::Now();
        if (virtualList.Update(static_cast<int64>((iteration + 1) * 16000000)) != Status::Ok)
        {
            return 6;
        }
        if (iteration >= WARMUP_ITERATIONS)
        {
            samples[iteration - WARMUP_ITERATIONS] = ElapsedMicroseconds(start);
        }
    }
    PrintPercentiles("No-op VirtualList::Update", samples, SAMPLE_COUNT);

    // 4. Repeated vs unique workload (cold + 2 long scroll passes + return to start).
    VirtualList uniqueList;
    if (uniqueList.TryInitialize({TOTAL_ROWS, MAX_SLOTS, SECTION_COUNT, 32}) != Status::Ok ||
        uniqueList.TrySetOptions(options) != Status::Ok || uniqueList.TrySetItems(uniqueRows, sections) != Status::Ok)
    {
        return 7;
    }
    int64 timestamp = 0;
    usize sampleIndex = 0;
    for (usize pass = 0; pass < 2; ++pass)
    {
        const usize stepCount = static_cast<usize>(uniqueList.GetScrollMaximum() / VIEWPORT_HEIGHT) + 1;
        for (usize step = 0; step < stepCount; ++step)
        {
            const float32 offset = static_cast<float32>(step) * VIEWPORT_HEIGHT;
            const timing::Timestamp start = timing::Now();
            uniqueList.SetScrollOffset(offset);
            if (uniqueList.Update(timestamp) != Status::Ok)
            {
                return 8;
            }
            if (sampleIndex < SAMPLE_COUNT)
            {
                samples[sampleIndex++] = ElapsedMicroseconds(start);
            }
            timestamp += 16000000;
        }
    }
    PrintPercentiles("Unique 1024-row scroll replay", samples, sampleIndex);
    const VirtualListMemory uniqueMem = uniqueList.GetMemoryReport();
    const VirtualListStats uniqueStats = uniqueList.GetStats();
    std::printf("  Unique memory: total=%zu B (sharedCache=%zu B [%zu/%zu], perRow=%zu B)\n",
                uniqueMem.TotalRetainedBytes,
                uniqueMem.SharedCacheBytes,
                uniqueMem.SharedCacheEntries,
                uniqueMem.SharedCacheCapacity,
                uniqueMem.PerRowStateBytes);
    std::printf("  Unique stats: hits=%llu misses=%llu evictions=%llu evals=%llu\n",
                static_cast<unsigned long long>(uniqueStats.CacheHits),
                static_cast<unsigned long long>(uniqueStats.CacheMisses),
                static_cast<unsigned long long>(uniqueStats.CacheEvictions),
                static_cast<unsigned long long>(uniqueStats.LayoutEvaluations));

    // 5. Synthetic wheel conversion trace (Pixel, Line, Page, boundary clamp, reversal).
    WheelTraceEntry trace{};
    static_cast<void>(virtualList.ApplyWheelScroll(0, 120.0, WheelDeltaMode::Pixels, 1, &trace));
    std::printf("  Wheel pixel: raw=%.1f css=%.1f %.1f->%.1f clamped=%d\n",
                trace.RawDelta,
                trace.CssPixels,
                trace.PreviousOffset,
                trace.NextOffset,
                trace.WasClamped ? 1 : 0);
    static_cast<void>(virtualList.ApplyWheelScroll(16000000, 7.5, WheelDeltaMode::Lines, 2, &trace));
    std::printf("  Wheel line:  raw=%.1f css=%.1f %.1f->%.1f clamped=%d\n",
                trace.RawDelta,
                trace.CssPixels,
                trace.PreviousOffset,
                trace.NextOffset,
                trace.WasClamped ? 1 : 0);
    static_cast<void>(virtualList.ApplyWheelScroll(32000000, 1.0, WheelDeltaMode::Pages, 3, &trace));
    std::printf("  Wheel page:  raw=%.1f css=%.1f %.1f->%.1f clamped=%d\n",
                trace.RawDelta,
                trace.CssPixels,
                trace.PreviousOffset,
                trace.NextOffset,
                trace.WasClamped ? 1 : 0);
    return 0;
}
