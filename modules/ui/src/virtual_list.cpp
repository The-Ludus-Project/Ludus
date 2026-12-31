#include <ludus/ui/virtual_list.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/utf8.hpp>

#include <cstring>
#include <new>
#include <string_view>

// Thanks to Juho Kim, Amy X. Zhang, Jihee Kim, Robert C. Miller and Krzysztof Z. Gajos,
// "Content-Aware Kinetic Scrolling for Supporting Web Page Navigation", UIST 2014,
// https://kgajos.seas.harvard.edu/papers/kim-uist14-caks.pdf: opt-in velocity slowdown near
// known section boundaries informs BoundarySlowdownMode (kept Off by default).
// Thanks to Philip Quinn, Sylvain Malacria, Géry Casiez, Andy Cockburn and Nicolas Roussel,
// "Exposing and Understanding Scrolling Transfer Functions", UIST 2012, Fig. 1 and methodology,
// https://direction.bordeaux.inria.fr/~roussel/publications/2012-UIST-scrolling-tf.pdf:
// explicit input-to-offset conversion and WheelTraceEntry expose transformation stages.
// Thanks to Takeo Igarashi and Ken Hinckley, "Speed-dependent Automatic Zooming for Browsing
// Large Documents", UIST 2000,
// https://www.microsoft.com/en-us/research/publication/speed-dependent-automatic-zooming-browsing-large-documents-3/:
// opt-in speed-coupled section overview informs OverviewMode without scaling live controls.
// Thanks to Steven H. Tang and Mark A. Linton, "Blending Structured Graphics and Layout",
// UIST 1994, https://doi.org/10.1145/192426.192493: shared template layout results are keyed
// by content/font/width inputs while per-instance bounds, identity and focus remain distinct.
// Thanks to Scott E. Hudson and John T. Stasko, "Animation Support in a User Interface Toolkit",
// UIST 1993, §4 and Figs. 6-8,
// https://sites.cc.gatech.edu/classes/AY2002/cs4470_fall/p57-hudson.pdf#page=7:
// row reflow transitions run against monotonic elapsed redraw timestamps and finish cleanly at
// the endpoint, with slot recycling immediately discarding any prior owner's transition.
// Thanks to Paul R. Calder and Mark A. Linton, "Glyphs: Flyweight Objects for User Interfaces",
// UIST 1990, https://doi.org/10.1145/97924.97935, and Calder & Weston, "Building User Interfaces
// with Shared Objects", §5.1 and Table 2: separate memory accounting tracks shared cache bytes
// independently from per-row and per-slot interaction state.

namespace ludus::ui
{
namespace
{
using foundation::BorrowedView;
using foundation::StringStatus;
using foundation::core::Array;
using foundation::math::Abs;
using foundation::math::Exp;
using foundation::math::IsFinite;
using foundation::math::Max;
using foundation::math::Min;

constexpr uint64 HASH_MULTIPLIER = 11400714819323198485ULL;
constexpr uint32 HASH_SHIFT = 32;
constexpr float64 DEFAULT_MINIMUM_HEIGHT = 1.0;
constexpr float64 SLOWDOWN_DAMPING_EPSILON = 1e-6;
constexpr float64 VELOCITY_STOP_EPSILON = 1e-9;
constexpr Color DEFAULT_FOCUSED_ROW_COLOR{0.2f, 0.4f, 0.8f, 1.0f};
constexpr Color DEFAULT_ROW_COLOR{0.12f, 0.14f, 0.18f, 1.0f};
constexpr float64 SMOOTHSTEP_CONSTANT_TERM = 3.0;

using SectionLabel = foundation::StaticString<MAXIMUM_SECTION_LABEL_BYTES>;

struct CacheKey final
{
    uint64 TemplateKey = 0;
    uint64 ContentRevision = 0;
    uint64 FontRevision = 0;
    uint32 AvailableWidthBits = 0;

    [[nodiscard]] bool operator==(const CacheKey& other) const noexcept
    {
        return TemplateKey == other.TemplateKey && ContentRevision == other.ContentRevision &&
               FontRevision == other.FontRevision && AvailableWidthBits == other.AvailableWidthBits;
    }
};

struct CacheEntry final
{
    CacheKey Key;
    float32 EvaluatedHeight = 0;
    uint64 LastUseStamp = 0;
    bool IsOccupied = false;
};

struct ActiveTransition final
{
    WidgetId OwnerRowId = 0;
    Rect StartBounds;
    Rect TargetBounds;
    int64 StartTimeNanoseconds = 0;
    int64 DurationNanoseconds = 0;
    bool IsActive = false;
};

struct HeightDelta final
{
    float64 Value = 0.0;
};

struct SectionStorage final
{
    WidgetId Id = 0;
    usize FirstRow = 0;
    usize RowCount = 0;
    SectionLabel Label;
};

[[nodiscard]] uint32 EncodeWidthBits(float32 width) noexcept
{
    // Normalize -0.0f to +0.0f so equivalent widths match in the selective cache.
    const float32 normalized = width == 0.0f ? 0.0f : width;
    uint32 bits = 0;
    std::memcpy(&bits, &normalized, sizeof(uint32));
    return bits;
}

[[nodiscard]] bool IsValidLabelText(BorrowedView<const char> label) noexcept
{
    if (label.IsValid() == false)
    {
        return false;
    }
    if (label.IsEmpty() == true)
    {
        return true;
    }
    if (label.GetSize() > MAXIMUM_SECTION_LABEL_BYTES)
    {
        return false;
    }
    const std::string_view view(label.GetDataOrNull(), label.GetSize());
    foundation::Utf8View validated;
    usize errorOffset = 0;
    return foundation::ValidateUtf8(view, validated, errorOffset) == StringStatus::Ok &&
           foundation::ValidateCString(view) == StringStatus::Ok;
}

[[nodiscard]] bool IsValidRow(const ListRow& row) noexcept
{
    return row.Id != 0 && IsFinite(row.Height) == true && row.Height > 0.0f && IsFinite(row.AvailableWidth) == true &&
           row.AvailableWidth >= 0.0f;
}

[[nodiscard]] bool IsValidOptions(const VirtualListOptions& options) noexcept
{
    return IsFinite(options.ViewportWidth) == true && options.ViewportWidth >= 0.0f &&
           IsFinite(options.ViewportHeight) == true && options.ViewportHeight >= 0.0f &&
           IsFinite(options.OverscanPixels) == true && options.OverscanPixels >= 0.0f &&
           IsFinite(options.RowGap) == true && options.RowGap >= 0.0f && options.Motion <= MotionMode::Reduced &&
           options.TransitionDurationNanoseconds >= 0 &&
           options.Slowdown <= BoundarySlowdownMode::OptInSectionSlowdown &&
           IsFinite(options.SlowdownRadiusPixels) == true && options.SlowdownRadiusPixels >= 0.0 &&
           IsFinite(options.SlowdownFactor) == true && options.SlowdownFactor > 0.0 && options.SlowdownFactor <= 1.0 &&
           IsFinite(options.SlowdownBypassSpeed) == true && options.SlowdownBypassSpeed >= 0.0 &&
           options.Overview <= OverviewMode::OptInFastTraversal && IsFinite(options.OverviewEnterSpeed) == true &&
           options.OverviewEnterSpeed >= 0.0 && IsFinite(options.OverviewExitSpeed) == true &&
           options.OverviewExitSpeed >= 0.0 && options.OverviewExitSpeed <= options.OverviewEnterSpeed &&
           IsFinite(options.KineticFriction) == true && options.KineticFriction > 0.0 &&
           IsFinite(options.KineticStopSpeed) == true && options.KineticStopSpeed >= 0.0;
}

[[nodiscard]] bool AreRectsEqual(const Rect& first, const Rect& second) noexcept
{
    return first.X == second.X && first.Y == second.Y && first.Width == second.Width && first.Height == second.Height;
}

[[nodiscard]] float32 LerpScalar(float32 start, float32 target, float64 progress) noexcept
{
    return static_cast<float32>(static_cast<float64>(start) +
                                (static_cast<float64>(target) - static_cast<float64>(start)) * progress);
}

[[nodiscard]] Rect InterpolateRect(const Rect& start, const Rect& target, float64 progress) noexcept
{
    return
    {
        .X = LerpScalar(start.X, target.X, progress),
        .Y = LerpScalar(start.Y, target.Y, progress),
        .Width = LerpScalar(start.Width, target.Width, progress),
        .Height = LerpScalar(start.Height, target.Height, progress),
    };
}

[[nodiscard]] float64
ComputeTransitionProgress(int64 nowNanoseconds, int64 startNanoseconds, int64 durationNanoseconds) noexcept
{
    if (durationNanoseconds <= 0 || nowNanoseconds >= startNanoseconds + durationNanoseconds)
    {
        return 1.0;
    }
    if (nowNanoseconds <= startNanoseconds)
    {
        return 0.0;
    }
    const float64 elapsed = static_cast<float64>(nowNanoseconds - startNanoseconds);
    const float64 linear = elapsed / static_cast<float64>(durationNanoseconds);
    // Smoothstep curve: continuous velocity at start and exact landing at 1.0.
    return linear * linear * (SMOOTHSTEP_CONSTANT_TERM - 2.0 * linear);
}

[[nodiscard]] usize NextPowerOfTwo(usize value) noexcept
{
    usize result = 1;
    while (result < value)
    {
        result *= 2;
    }
    return result;
}
} // namespace

float32 ScrollTransition::ComputeProgress(float32 offset) const noexcept
{
    if (IsFinite(offset) == false || IsFinite(StartOffset) == false || IsFinite(EndOffset) == false ||
        EndOffset <= StartOffset || offset <= StartOffset)
    {
        return 0;
    }
    if (offset >= EndOffset)
    {
        return 1;
    }
    // Widen before subtraction so even opposite finite extremes have a finite span.
    const float64 start = static_cast<float64>(StartOffset);
    return static_cast<float32>((static_cast<float64>(offset) - start) / (static_cast<float64>(EndOffset) - start));
}

float64 ConvertWheelDeltaToCssPixels(float64 delta, WheelDeltaMode mode, float64 viewportHeightCss) noexcept
{
    if (IsFinite(delta) == false)
    {
        return 0.0;
    }
    if (mode == WheelDeltaMode::Lines)
    {
        return delta * WHEEL_PIXELS_PER_LINE;
    }
    if (mode == WheelDeltaMode::Pages)
    {
        if (IsFinite(viewportHeightCss) == false || viewportHeightCss <= 0.0)
        {
            return 0.0;
        }
        return delta * viewportHeightCss;
    }
    return delta;
}

struct VirtualList::State final
{
    VirtualListConfig Config;
    VirtualListOptions Options;
    Array<ListRow> Rows;
    Array<float64> FenwickTree;
    Array<WidgetId> RowSectionIds;
    Array<WidgetId> IdHashTable;
    Array<SectionStorage> Sections;
    Array<SectionSnapshot> SectionViews;
    Array<VisibleSlot> Slots;
    Array<VisibleSlot> PreviousSlots;
    Array<ActiveTransition> Transitions;
    Array<ActiveTransition> PreviousTransitions;
    Array<CacheEntry> Cache;
    usize RowCount = 0;
    usize SectionCount = 0;
    usize VisibleSlotCount = 0;
    usize PreviousVisibleSlotCount = 0;
    float64 ScrollOffset = 0.0;
    float64 KineticVelocity = 0.0;
    float64 AnchorWithinRow = 0.0;
    WidgetId FocusedRowId = 0;
    WidgetId AnchoredRowId = 0;
    WidgetId AnchoredSectionId = 0;
    uint64 CacheStamp = 0;
    uint64 LastSeenFontRevision = 1;
    bool IsDataDirty = true;
    bool IsLayoutDirty = true;
    bool IsOverviewActive = false;
    bool HasPreviousUpdate = false;
    VirtualListRevisions Revisions;
    VirtualListStats Stats;

    [[nodiscard]] bool TryAllocate(const VirtualListConfig& config) noexcept
    {
        const usize hashCapacity = NextPowerOfTwo(config.MaxRows * 2);
        const bool isRowsOk =
            Rows.TryResize(config.MaxRows) == true && FenwickTree.TryResize(config.MaxRows + 1) == true &&
            RowSectionIds.TryResize(config.MaxRows) == true && IdHashTable.TryResize(hashCapacity) == true;
        const bool isSlotsOk = Slots.TryResize(config.MaxVisibleSlots) == true &&
                               PreviousSlots.TryResize(config.MaxVisibleSlots) == true &&
                               Transitions.TryResize(config.MaxVisibleSlots) == true &&
                               PreviousTransitions.TryResize(config.MaxVisibleSlots) == true;
        const bool isSectionsOk = config.MaxSections == 0 || (Sections.TryResize(config.MaxSections) == true &&
                                                              SectionViews.TryResize(config.MaxSections) == true);
        const bool isCacheOk =
            config.MaxSharedCacheEntries == 0 || Cache.TryResize(config.MaxSharedCacheEntries) == true;
        return isRowsOk == true && isSlotsOk == true && isSectionsOk == true && isCacheOk == true;
    }

    void ClearFenwick() noexcept
    {
        for (float64& entry : FenwickTree)
        {
            entry = 0.0;
        }
    }

    void FenwickAdd(usize rowIndex, HeightDelta delta) noexcept
    {
        usize index = rowIndex + 1;
        while (index <= RowCount)
        {
            FenwickTree[index] += delta.Value;
            index += index & (~index + 1);
        }
    }

    [[nodiscard]] float64 FenwickPrefix(usize exclusiveEnd) const noexcept
    {
        float64 sum = 0.0;
        usize index = exclusiveEnd;
        while (index > 0)
        {
            sum += FenwickTree[index];
            index -= index & (~index + 1);
        }
        return sum;
    }

    [[nodiscard]] float64 GetRowTopOffset(usize rowIndex) const noexcept
    {
        if (rowIndex == 0 || RowCount == 0)
        {
            return 0.0;
        }
        const usize clamped = Min(rowIndex, RowCount);
        return FenwickPrefix(clamped) + static_cast<float64>(clamped) * static_cast<float64>(Options.RowGap);
    }

    [[nodiscard]] float64 GetTotalHeight() const noexcept
    {
        if (RowCount == 0)
        {
            return 0.0;
        }
        return FenwickPrefix(RowCount) + static_cast<float64>(RowCount - 1) * static_cast<float64>(Options.RowGap);
    }

    [[nodiscard]] float64 GetScrollMaximum() const noexcept
    {
        return Max(0.0, GetTotalHeight() - static_cast<float64>(Options.ViewportHeight));
    }

    void ClampScroll() noexcept
    {
        const float64 maximum = GetScrollMaximum();
        if (ScrollOffset < 0.0)
        {
            ScrollOffset = 0.0;
        }
        else if (ScrollOffset > maximum)
        {
            ScrollOffset = maximum;
        }
    }

    [[nodiscard]] usize FindRowAtOffset(float64 targetOffset) const noexcept
    {
        if (RowCount == 0)
        {
            return kRoot;
        }
        if (targetOffset <= 0.0)
        {
            return 0;
        }
        usize low = 0;
        usize high = RowCount - 1;
        while (low < high)
        {
            const usize middle = low + (high - low) / 2;
            const float64 rowEnd = GetRowTopOffset(middle) + static_cast<float64>(Rows[middle].Height);
            if (rowEnd <= targetOffset)
            {
                low = middle + 1;
            }
            else
            {
                high = middle;
            }
        }
        return low;
    }

    void RebuildIdTable() noexcept
    {
        for (WidgetId& entry : IdHashTable)
        {
            entry = 0;
        }
        const usize mask = IdHashTable.GetSize() - 1;
        for (usize index = 0; index < RowCount; ++index)
        {
            const WidgetId id = Rows[index].Id;
            usize slot = static_cast<usize>((id ^ (id >> HASH_SHIFT)) * HASH_MULTIPLIER) & mask;
            while (IdHashTable[slot] != 0)
            {
                slot = (slot + 1) & mask;
            }
            IdHashTable[slot] = index + 1;
        }
    }

    [[nodiscard]] usize FindRowIndex(WidgetId id) const noexcept
    {
        if (id == 0 || RowCount == 0 || IdHashTable.GetSize() == 0)
        {
            return kRoot;
        }
        const usize mask = IdHashTable.GetSize() - 1;
        usize slot = static_cast<usize>((id ^ (id >> HASH_SHIFT)) * HASH_MULTIPLIER) & mask;
        while (IdHashTable[slot] != 0)
        {
            const usize rowIndex = static_cast<usize>(IdHashTable[slot] - 1);
            if (Rows[rowIndex].Id == id)
            {
                return rowIndex;
            }
            slot = (slot + 1) & mask;
        }
        return kRoot;
    }

    void RefreshSectionViews() noexcept
    {
        for (usize index = 0; index < SectionCount; ++index)
        {
            const SectionStorage& storage = Sections[index];
            const float64 offsetY = GetRowTopOffset(storage.FirstRow);
            const usize lastExclusive = storage.FirstRow + storage.RowCount;
            const float64 endOffsetY = storage.RowCount == 0 ? offsetY
                                                             : GetRowTopOffset(lastExclusive - 1) +
                                                                   static_cast<float64>(Rows[lastExclusive - 1].Height);
            SectionViews[index] =
            {
                .Id = storage.Id,
                .FirstRow = storage.FirstRow,
                .RowCount = storage.RowCount,
                .OffsetY = static_cast<float32>(offsetY),
                .Height = static_cast<float32>(Max(0.0, endOffsetY - offsetY)),
                .Label = {storage.Label.GetData(), storage.Label.GetSize()},
            };
        }
    }

    void CaptureDefaultAnchor() noexcept
    {
        if (RowCount == 0)
        {
            AnchoredRowId = 0;
            AnchoredSectionId = 0;
            AnchorWithinRow = 0.0;
            return;
        }
        const usize index = FindRowAtOffset(ScrollOffset);
        if (index != kRoot)
        {
            AnchoredRowId = Rows[index].Id;
            AnchoredSectionId = RowSectionIds[index];
            AnchorWithinRow = ScrollOffset - GetRowTopOffset(index);
        }
    }

    void DiscardAllTransitions() noexcept
    {
        for (ActiveTransition& transition : Transitions)
        {
            if (transition.IsActive == true)
            {
                ++Stats.DiscardedAnimations;
                transition = {};
            }
        }
        Stats.ActiveAnimations = 0;
    }

    void InvalidateCache() noexcept
    {
        for (CacheEntry& entry : Cache)
        {
            if (entry.IsOccupied == true)
            {
                entry = {};
                ++Stats.Invalidations;
            }
        }
        ++Revisions.Cache;
    }

    [[nodiscard]] bool HasActiveTransition() const noexcept
    {
        for (usize index = 0; index < VisibleSlotCount; ++index)
        {
            if (Transitions[index].IsActive == true)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] float32 ResolveRowLayout(const ListRow& row, bool& outDidReuse) noexcept
    {
        outDidReuse = false;
        const float32 width = row.AvailableWidth > 0.0f ? row.AvailableWidth : Options.ViewportWidth;
        if (Options.IsSelectiveCacheEnabled == false || row.TemplateKey == 0 || Config.MaxSharedCacheEntries == 0)
        {
            ++Stats.LayoutEvaluations;
            return row.Height;
        }
        const CacheKey key
        {
            .TemplateKey = row.TemplateKey,
            .ContentRevision = row.ContentRevision,
            .FontRevision = Options.FontRevision,
            .AvailableWidthBits = EncodeWidthBits(width),
        };
        usize freeSlot = Config.MaxSharedCacheEntries;
        usize oldestSlot = 0;
        uint64 oldestStamp = Cache[0].LastUseStamp;
        for (usize index = 0; index < Config.MaxSharedCacheEntries; ++index)
        {
            CacheEntry& entry = Cache[index];
            if (entry.IsOccupied == true && entry.Key == key)
            {
                entry.LastUseStamp = ++CacheStamp;
                outDidReuse = true;
                ++Stats.CacheHits;
                return entry.EvaluatedHeight;
            }
            if (entry.IsOccupied == false && freeSlot == Config.MaxSharedCacheEntries)
            {
                freeSlot = index;
            }
            if (entry.LastUseStamp < oldestStamp)
            {
                oldestStamp = entry.LastUseStamp;
                oldestSlot = index;
            }
        }
        // Cache miss: evaluate fresh height and store under bounded LRU eviction.
        ++Stats.LayoutEvaluations;
        ++Stats.CacheMisses;
        const float32 evaluated = row.Height;
        usize targetSlot = freeSlot;
        if (targetSlot == Config.MaxSharedCacheEntries)
        {
            targetSlot = oldestSlot;
            ++Stats.CacheEvictions;
            ++Revisions.Cache;
        }
        Cache[targetSlot] =
        {
            .Key = key,
            .EvaluatedHeight = evaluated,
            .LastUseStamp = ++CacheStamp,
            .IsOccupied = true,
        };
        return evaluated;
    }

    [[nodiscard]] usize FindPreviousSlotForRow(WidgetId rowId) const noexcept
    {
        for (usize index = 0; index < PreviousVisibleSlotCount; ++index)
        {
            if (PreviousSlots[index].RowId == rowId)
            {
                return index;
            }
        }
        return PreviousVisibleSlotCount;
    }

    void UpdateOverviewState() noexcept
    {
        if (Options.Overview == OverviewMode::Off || Options.Motion == MotionMode::Reduced)
        {
            IsOverviewActive = false;
            return;
        }
        const float64 speed = Abs(KineticVelocity);
        if (IsOverviewActive == false && speed >= Options.OverviewEnterSpeed)
        {
            IsOverviewActive = true;
        }
        else if (IsOverviewActive == true && speed <= Options.OverviewExitSpeed)
        {
            IsOverviewActive = false;
        }
    }

    [[nodiscard]] bool DidSlotsChange() const noexcept
    {
        if (HasPreviousUpdate == false || VisibleSlotCount != PreviousVisibleSlotCount)
        {
            return true;
        }
        for (usize index = 0; index < VisibleSlotCount; ++index)
        {
            const VisibleSlot& current = Slots[index];
            const VisibleSlot& previous = PreviousSlots[index];
            if (current.RowId != previous.RowId || current.SectionId != previous.SectionId ||
                current.IsVisible != previous.IsVisible || current.IsEnabled != previous.IsEnabled ||
                current.IsFocusable != previous.IsFocusable || current.IsFocused != previous.IsFocused ||
                current.IsAnimating != previous.IsAnimating ||
                AreRectsEqual(current.Bounds, previous.Bounds) == false ||
                AreRectsEqual(current.TargetBounds, previous.TargetBounds) == false)
            {
                return true;
            }
        }
        return false;
    }
};

VirtualList::~VirtualList() noexcept
{
    delete mStateOrNull;
}

Status VirtualList::TryInitialize(const VirtualListConfig& config) noexcept
{
    if (mStateOrNull != nullptr)
    {
        return Status::InvalidState;
    }
    if (config.MaxRows == 0 || config.MaxVisibleSlots == 0)
    {
        return Status::InvalidDescription;
    }
    State* stateOrNull = new (std::nothrow) State;
    if (stateOrNull == nullptr)
    {
        return Status::OutOfMemory;
    }
    if (stateOrNull->TryAllocate(config) == false)
    {
        delete stateOrNull;
        return Status::OutOfMemory;
    }
    stateOrNull->Config = config;
    mStateOrNull = stateOrNull;
    return Status::Ok;
}

Status VirtualList::TrySetItems(BorrowedView<const ListRow> rows, BorrowedView<const ListSection> sections) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    if (rows.IsValid() == false || sections.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    State& state = *mStateOrNull;
    if (rows.GetSize() > state.Config.MaxRows || sections.GetSize() > state.Config.MaxSections)
    {
        return Status::CapacityExceeded;
    }
    // Validate rows and check uniqueness using the preallocated hash table.
    for (WidgetId& entry : state.IdHashTable)
    {
        entry = 0;
    }
    const usize mask = state.IdHashTable.GetSize() - 1;
    for (usize index = 0; index < rows.GetSize(); ++index)
    {
        const ListRow& row = rows[index];
        if (IsValidRow(row) == false)
        {
            state.RebuildIdTable();
            return Status::InvalidDescription;
        }
        usize slot = static_cast<usize>((row.Id ^ (row.Id >> HASH_SHIFT)) * HASH_MULTIPLIER) & mask;
        while (state.IdHashTable[slot] != 0 && state.IdHashTable[slot] != row.Id)
        {
            slot = (slot + 1) & mask;
        }
        if (state.IdHashTable[slot] != 0)
        {
            state.RebuildIdTable();
            return Status::DuplicateId;
        }
        state.IdHashTable[slot] = row.Id;
    }
    // Validate contiguous ascending sections and unique section IDs.
    usize nextAllowedRow = 0;
    for (usize index = 0; index < sections.GetSize(); ++index)
    {
        const ListSection& section = sections[index];
        if (section.Id == 0 || section.RowCount == 0 || section.FirstRow < nextAllowedRow ||
            section.FirstRow > rows.GetSize() || section.RowCount > rows.GetSize() - section.FirstRow ||
            IsValidLabelText(section.Label) == false)
        {
            state.RebuildIdTable();
            return Status::InvalidDescription;
        }
        for (usize earlier = 0; earlier < index; ++earlier)
        {
            if (sections[earlier].Id == section.Id)
            {
                state.RebuildIdTable();
                return Status::DuplicateId;
            }
        }
        nextAllowedRow = section.FirstRow + section.RowCount;
    }

    // Commit rows, Fenwick tree, ID table and sections.
    state.RowCount = rows.GetSize();
    state.ClearFenwick();
    for (usize index = 0; index < state.RowCount; ++index)
    {
        state.Rows[index] = rows[index];
        state.RowSectionIds[index] = 0;
        state.FenwickAdd(index, {static_cast<float64>(rows[index].Height)});
    }
    state.RebuildIdTable();

    state.SectionCount = sections.GetSize();
    for (usize index = 0; index < state.SectionCount; ++index)
    {
        const ListSection& section = sections[index];
        SectionStorage& storage = state.Sections[index];
        storage.Id = section.Id;
        storage.FirstRow = section.FirstRow;
        storage.RowCount = section.RowCount;
        storage.Label.Clear();
        if (section.Label.IsEmpty() == false)
        {
            const std::string_view labelView(section.Label.GetDataOrNull(), section.Label.GetSize());
            static_cast<void>(storage.Label.TryAssign(labelView));
        }
        for (usize rowIndex = section.FirstRow; rowIndex < section.FirstRow + section.RowCount; ++rowIndex)
        {
            state.RowSectionIds[rowIndex] = section.Id;
        }
    }
    state.RefreshSectionViews();

    if (state.FocusedRowId != 0 && state.FindRowIndex(state.FocusedRowId) == kRoot)
    {
        state.FocusedRowId = 0;
    }
    if (state.AnchoredRowId != 0)
    {
        const usize anchorIndex = state.FindRowIndex(state.AnchoredRowId);
        if (anchorIndex == kRoot)
        {
            state.AnchoredRowId = 0;
            state.AnchoredSectionId = 0;
            state.AnchorWithinRow = 0.0;
        }
        else
        {
            state.AnchoredSectionId = state.RowSectionIds[anchorIndex];
        }
    }
    state.ClampScroll();
    if (state.AnchoredRowId == 0)
    {
        state.CaptureDefaultAnchor();
    }
    state.InvalidateCache();
    ++state.Revisions.Data;
    state.IsDataDirty = true;
    state.IsLayoutDirty = true;
    state.Stats.TotalRows = state.RowCount;
    return Status::Ok;
}

Status VirtualList::TrySetOptions(const VirtualListOptions& options) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    if (IsValidOptions(options) == false)
    {
        return Status::InvalidDescription;
    }
    State& state = *mStateOrNull;
    // Check whether any option actually changed so no-op updates stay skipped.
    if (options.ViewportWidth == state.Options.ViewportWidth &&
        options.ViewportHeight == state.Options.ViewportHeight &&
        options.OverscanPixels == state.Options.OverscanPixels && options.RowGap == state.Options.RowGap &&
        options.FontRevision == state.Options.FontRevision && options.Motion == state.Options.Motion &&
        options.TransitionDurationNanoseconds == state.Options.TransitionDurationNanoseconds &&
        options.Slowdown == state.Options.Slowdown &&
        options.SlowdownRadiusPixels == state.Options.SlowdownRadiusPixels &&
        options.SlowdownFactor == state.Options.SlowdownFactor &&
        options.SlowdownBypassSpeed == state.Options.SlowdownBypassSpeed &&
        options.Overview == state.Options.Overview && options.OverviewEnterSpeed == state.Options.OverviewEnterSpeed &&
        options.OverviewExitSpeed == state.Options.OverviewExitSpeed &&
        options.KineticFriction == state.Options.KineticFriction &&
        options.KineticStopSpeed == state.Options.KineticStopSpeed &&
        options.IsSelectiveCacheEnabled == state.Options.IsSelectiveCacheEnabled && state.HasPreviousUpdate == true)
    {
        return Status::Ok;
    }
    const bool hasFontChange = options.FontRevision != state.LastSeenFontRevision;
    const bool hasWidthChange = options.ViewportWidth != state.Options.ViewportWidth;
    state.Options = options;
    if (hasFontChange == true)
    {
        state.LastSeenFontRevision = options.FontRevision;
        state.InvalidateCache();
    }
    else if (hasWidthChange == true)
    {
        // Only invalidate cache entries when shared width inputs could change.
        ++state.Stats.Invalidations;
        ++state.Revisions.Cache;
    }
    if (options.Motion == MotionMode::Reduced)
    {
        state.KineticVelocity = 0.0;
        state.IsOverviewActive = false;
        state.DiscardAllTransitions();
    }
    state.UpdateOverviewState();
    state.ClampScroll();
    state.RefreshSectionViews();
    ++state.Revisions.Layout;
    state.IsLayoutDirty = true;
    return Status::Ok;
}

Status VirtualList::TrySetRowHeight(usize rowIndex, RowHeightUpdate update) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mStateOrNull;
    const float32 newHeight = update.Height;
    const uint64 newContentRevision = update.ContentRevision;
    if (rowIndex >= state.RowCount || IsFinite(newHeight) == false || newHeight <= 0.0f)
    {
        return Status::InvalidDescription;
    }
    ListRow& row = state.Rows[rowIndex];
    const float64 oldHeight = static_cast<float64>(row.Height);
    const float64 heightDelta = static_cast<float64>(newHeight) - oldHeight;
    if (heightDelta == 0.0 && row.ContentRevision == newContentRevision)
    {
        return Status::Ok;
    }

    // Track anchor identity before mutating heights so a row resize above it keeps it stationary.
    const usize anchorIndex =
        state.AnchoredRowId != 0 ? state.FindRowIndex(state.AnchoredRowId) : state.FindRowAtOffset(state.ScrollOffset);
    const float64 anchorBeforeOffset = anchorIndex != kRoot ? state.GetRowTopOffset(anchorIndex) : 0.0;
    const float64 offsetWithinAnchor = anchorIndex != kRoot ? state.ScrollOffset - anchorBeforeOffset : 0.0;

    row.Height = newHeight;
    row.ContentRevision = newContentRevision;
    state.FenwickAdd(rowIndex, {heightDelta});
    state.RefreshSectionViews();

    if (anchorIndex != kRoot && rowIndex < anchorIndex)
    {
        const float64 anchorAfterOffset = state.GetRowTopOffset(anchorIndex);
        state.ScrollOffset = anchorAfterOffset + offsetWithinAnchor;
    }
    state.ClampScroll();
    ++state.Stats.Invalidations;
    ++state.Revisions.Data;
    ++state.Revisions.Layout;
    state.IsDataDirty = true;
    state.IsLayoutDirty = true;
    return Status::Ok;
}

Status VirtualList::TrySetRowAvailableWidth(usize rowIndex, float32 availableWidth) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mStateOrNull;
    if (rowIndex >= state.RowCount || IsFinite(availableWidth) == false || availableWidth < 0.0f)
    {
        return Status::InvalidDescription;
    }
    if (state.Rows[rowIndex].AvailableWidth == availableWidth)
    {
        return Status::Ok;
    }
    state.Rows[rowIndex].AvailableWidth = availableWidth;
    ++state.Stats.Invalidations;
    ++state.Revisions.Layout;
    state.IsLayoutDirty = true;
    return Status::Ok;
}

Status VirtualList::TrySetRowContentRevision(usize rowIndex, uint64 newContentRevision) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mStateOrNull;
    if (rowIndex >= state.RowCount)
    {
        return Status::InvalidDescription;
    }
    if (state.Rows[rowIndex].ContentRevision == newContentRevision)
    {
        return Status::Ok;
    }
    state.Rows[rowIndex].ContentRevision = newContentRevision;
    ++state.Stats.Invalidations;
    ++state.Revisions.Data;
    ++state.Revisions.Cache;
    state.IsDataDirty = true;
    state.IsLayoutDirty = true;
    return Status::Ok;
}

void VirtualList::SetScrollOffset(float32 offset) noexcept
{
    if (mStateOrNull == nullptr || IsFinite(offset) == false)
    {
        return;
    }
    State& state = *mStateOrNull;
    const float64 previous = state.ScrollOffset;
    state.ScrollOffset = static_cast<float64>(offset);
    state.ClampScroll();
    if (state.ScrollOffset != previous)
    {
        state.CaptureDefaultAnchor();
        ++state.Revisions.Layout;
        state.IsLayoutDirty = true;
    }
}

float32 VirtualList::ApplyWheelScroll(int64 timestampNanoseconds,
                                      float64 delta,
                                      WheelDeltaMode mode,
                                      uint64 frameIndex,
                                      WheelTraceEntry* outTraceOrNull) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return 0.0f;
    }
    State& state = *mStateOrNull;
    const float64 cssPixels =
        ConvertWheelDeltaToCssPixels(delta, mode, static_cast<float64>(state.Options.ViewportHeight));
    const float64 previous = state.ScrollOffset;
    const float64 unclamped = previous + cssPixels;
    state.ScrollOffset = unclamped;
    state.ClampScroll();
    const bool wasClamped = state.ScrollOffset != unclamped;
    if (state.ScrollOffset != previous)
    {
        state.CaptureDefaultAnchor();
        ++state.Revisions.Layout;
        state.IsLayoutDirty = true;
    }
    if (outTraceOrNull != nullptr)
    {
        *outTraceOrNull =
        {
            .TimestampNanoseconds = timestampNanoseconds,
            .RawDelta = delta,
            .Mode = mode,
            .CssPixels = cssPixels,
            .PreviousOffset = static_cast<float32>(previous),
            .NextOffset = static_cast<float32>(state.ScrollOffset),
            .WasClamped = wasClamped,
            .FrameIndex = frameIndex,
        };
    }
    return static_cast<float32>(state.ScrollOffset);
}

void VirtualList::SetKineticVelocity(float64 pixelsPerSecond) noexcept
{
    if (mStateOrNull == nullptr || IsFinite(pixelsPerSecond) == false)
    {
        return;
    }
    State& state = *mStateOrNull;
    if (state.Options.Motion == MotionMode::Reduced)
    {
        state.KineticVelocity = 0.0;
        state.IsOverviewActive = false;
        return;
    }
    state.KineticVelocity = pixelsPerSecond;
    state.UpdateOverviewState();
}

float32 VirtualList::StepKineticScroll(float64 deltaSeconds) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return 0.0f;
    }
    State& state = *mStateOrNull;
    if (state.Options.Motion == MotionMode::Reduced || IsFinite(deltaSeconds) == false || deltaSeconds <= 0.0)
    {
        if (state.Options.Motion == MotionMode::Reduced)
        {
            state.KineticVelocity = 0.0;
            state.IsOverviewActive = false;
        }
        return static_cast<float32>(state.ScrollOffset);
    }
    if (Abs(state.KineticVelocity) <= VELOCITY_STOP_EPSILON)
    {
        state.KineticVelocity = 0.0;
        state.UpdateOverviewState();
        return static_cast<float32>(state.ScrollOffset);
    }

    float64 speedMultiplier = 1.0;
    const float64 speed = Abs(state.KineticVelocity);
    if (state.Options.Slowdown == BoundarySlowdownMode::OptInSectionSlowdown &&
        state.Options.SlowdownRadiusPixels > 0.0 && speed < state.Options.SlowdownBypassSpeed)
    {
        for (usize index = 0; index < state.SectionCount; ++index)
        {
            const float64 boundary = static_cast<float64>(state.SectionViews[index].OffsetY);
            const float64 distance = Abs(boundary - state.ScrollOffset);
            if (distance < state.Options.SlowdownRadiusPixels)
            {
                const float64 proximity = 1.0 - (distance / state.Options.SlowdownRadiusPixels);
                const float64 factor = 1.0 - proximity * (1.0 - state.Options.SlowdownFactor);
                speedMultiplier = Min(speedMultiplier, Max(SLOWDOWN_DAMPING_EPSILON, factor));
            }
        }
        if (speedMultiplier < 1.0)
        {
            ++state.Stats.SectionSlowdownSteps;
        }
    }

    const float64 decay = Exp(-state.Options.KineticFriction * deltaSeconds);
    const float64 effectiveVelocity = state.KineticVelocity * speedMultiplier;
    const float64 previous = state.ScrollOffset;
    const float64 unclamped = previous + effectiveVelocity * deltaSeconds;
    state.ScrollOffset = unclamped;
    state.ClampScroll();
    if (state.ScrollOffset != unclamped)
    {
        state.KineticVelocity = 0.0;
    }
    else
    {
        state.KineticVelocity *= decay;
        if (Abs(state.KineticVelocity) < state.Options.KineticStopSpeed)
        {
            state.KineticVelocity = 0.0;
        }
    }
    if (state.ScrollOffset != previous)
    {
        state.CaptureDefaultAnchor();
        ++state.Revisions.Layout;
        state.IsLayoutDirty = true;
    }
    state.UpdateOverviewState();
    return static_cast<float32>(state.ScrollOffset);
}

bool VirtualList::TrySetFocusedRow(WidgetId id) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return false;
    }
    State& state = *mStateOrNull;
    if (id == 0)
    {
        if (state.FocusedRowId != 0)
        {
            state.FocusedRowId = 0;
            state.IsLayoutDirty = true;
        }
        return true;
    }
    const usize index = state.FindRowIndex(id);
    if (index == kRoot || state.Rows[index].IsEnabled == false || state.Rows[index].IsFocusable == false)
    {
        return false;
    }
    if (state.FocusedRowId != id)
    {
        state.FocusedRowId = id;
        state.IsLayoutDirty = true;
    }
    return true;
}

WidgetId VirtualList::MoveFocus(bool isForward) noexcept
{
    if (mStateOrNull == nullptr || mStateOrNull->RowCount == 0)
    {
        return 0;
    }
    State& state = *mStateOrNull;
    const usize current = state.FocusedRowId == 0 ? kRoot : state.FindRowIndex(state.FocusedRowId);
    usize candidate = current == kRoot ? (isForward == true ? state.RowCount - 1 : 0) : current;
    for (usize step = 0; step < state.RowCount; ++step)
    {
        candidate =
            isForward == true ? (candidate + 1) % state.RowCount : (candidate + state.RowCount - 1) % state.RowCount;
        if (state.Rows[candidate].IsEnabled == true && state.Rows[candidate].IsFocusable == true)
        {
            if (state.FocusedRowId != state.Rows[candidate].Id)
            {
                state.FocusedRowId = state.Rows[candidate].Id;
                state.IsLayoutDirty = true;
            }
            return state.FocusedRowId;
        }
    }
    return 0;
}

float32 VirtualList::RevealRow(WidgetId id) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return 0.0f;
    }
    State& state = *mStateOrNull;
    const usize index = state.FindRowIndex(id);
    if (index == kRoot)
    {
        return static_cast<float32>(state.ScrollOffset);
    }
    const float64 rowTop = state.GetRowTopOffset(index);
    const float64 rowBottom = rowTop + static_cast<float64>(state.Rows[index].Height);
    const float64 viewTop = state.ScrollOffset;
    const float64 viewBottom = viewTop + static_cast<float64>(state.Options.ViewportHeight);
    const float64 previous = state.ScrollOffset;
    if (rowTop < viewTop)
    {
        state.ScrollOffset = rowTop;
    }
    else if (rowBottom > viewBottom)
    {
        state.ScrollOffset = rowBottom - static_cast<float64>(state.Options.ViewportHeight);
    }
    state.ClampScroll();
    if (state.ScrollOffset != previous)
    {
        state.CaptureDefaultAnchor();
        ++state.Revisions.Layout;
        state.IsLayoutDirty = true;
    }
    return static_cast<float32>(state.ScrollOffset);
}

bool VirtualList::TryAnchorRow(WidgetId id) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return false;
    }
    State& state = *mStateOrNull;
    const usize index = state.FindRowIndex(id);
    if (index == kRoot)
    {
        return false;
    }
    state.AnchoredRowId = id;
    state.AnchoredSectionId = state.RowSectionIds[index];
    state.AnchorWithinRow = state.ScrollOffset - state.GetRowTopOffset(index);
    return true;
}

Status VirtualList::Update(int64 nowNanoseconds) noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mStateOrNull;
    if (state.IsDataDirty == false && state.IsLayoutDirty == false && state.HasActiveTransition() == false)
    {
        ++state.Stats.SkippedUpdates;
        return Status::Ok;
    }

    // Preserve previous slot and transition snapshots for recycling detection and aliasing-free matching.
    state.PreviousVisibleSlotCount = state.VisibleSlotCount;
    for (usize index = 0; index < state.PreviousVisibleSlotCount; ++index)
    {
        state.PreviousSlots[index] = state.Slots[index];
        state.PreviousTransitions[index] = state.Transitions[index];
        state.Transitions[index] = {};
    }
    for (usize index = state.PreviousVisibleSlotCount; index < state.Config.MaxVisibleSlots; ++index)
    {
        state.PreviousTransitions[index] = {};
        state.Transitions[index] = {};
    }

    // Also preserve active transitions indexed by old slot so surviving rows keep their trajectory.
    usize newCount = 0;
    const float64 overscan = static_cast<float64>(state.Options.OverscanPixels);
    const float64 rangeStart = Max(0.0, state.ScrollOffset - overscan);
    const float64 rangeEnd = state.ScrollOffset + static_cast<float64>(state.Options.ViewportHeight) + overscan;
    const Rect viewportClip{0.0f, 0.0f, state.Options.ViewportWidth, state.Options.ViewportHeight};

    if (state.RowCount > 0 && state.Options.ViewportHeight > 0.0f)
    {
        usize rowIndex = state.FindRowAtOffset(rangeStart);
        while (rowIndex < state.RowCount && newCount < state.Config.MaxVisibleSlots)
        {
            const float64 rowTop = state.GetRowTopOffset(rowIndex);
            if (rowTop >= rangeEnd)
            {
                break;
            }
            const ListRow& row = state.Rows[rowIndex];
            bool didReuse = false;
            const float32 evaluatedHeight = state.ResolveRowLayout(row, didReuse);
            const float32 rowWidth = row.AvailableWidth > 0.0f ? row.AvailableWidth : state.Options.ViewportWidth;
            const float32 localY = static_cast<float32>(rowTop - state.ScrollOffset);
            const Rect targetBounds{0.0f,
                                    localY,
                                    rowWidth,
                                    Max(static_cast<float32>(DEFAULT_MINIMUM_HEIGHT), evaluatedHeight)};
            const bool isVisible = targetBounds.Y + targetBounds.Height > 0.0f &&
                                   targetBounds.Y < state.Options.ViewportHeight && rowWidth > 0.0f;

            // Match surviving rows by WidgetId regardless of recycled slot index.
            const usize previousIndex = state.FindPreviousSlotForRow(row.Id);
            const bool wasSurviving = previousIndex < state.PreviousVisibleSlotCount;
            const bool wasRecycled = wasSurviving == false;
            if (wasRecycled == true)
            {
                ++state.Stats.RecycledSlots;
            }
            else
            {
                ++state.Stats.ReusedSlots;
            }

            Rect currentBounds = targetBounds;
            bool isAnimating = false;
            ActiveTransition& slotTransition = state.Transitions[newCount];

            // Copy any still-active transition belonging to the same RowId from the prior snapshot.
            ActiveTransition previousTransition{};
            if (wasSurviving == true && state.PreviousTransitions[previousIndex].OwnerRowId == row.Id &&
                state.PreviousTransitions[previousIndex].IsActive == true)
            {
                previousTransition = state.PreviousTransitions[previousIndex];
                state.PreviousTransitions[previousIndex].IsActive = false;
            }

            if (state.Options.Motion == MotionMode::Reduced || state.Options.TransitionDurationNanoseconds <= 0)
            {
                if (previousTransition.IsActive == true)
                {
                    ++state.Stats.DiscardedAnimations;
                }
                slotTransition = {};
            }
            else if (wasSurviving == true)
            {
                const Rect& previousTarget = state.PreviousSlots[previousIndex].TargetBounds;
                const bool didTargetChange = AreRectsEqual(previousTarget, targetBounds) == false;
                if (didTargetChange == true)
                {
                    // Start a new reflow transition from the row's current displayed geometry.
                    slotTransition =
                    {
                        .OwnerRowId = row.Id,
                        .StartBounds = state.PreviousSlots[previousIndex].Bounds,
                        .TargetBounds = targetBounds,
                        .StartTimeNanoseconds = nowNanoseconds,
                        .DurationNanoseconds = state.Options.TransitionDurationNanoseconds,
                        .IsActive = true,
                    };
                }
                else if (previousTransition.IsActive == true)
                {
                    slotTransition = previousTransition;
                }
                else
                {
                    slotTransition = {};
                }
                if (slotTransition.IsActive == true)
                {
                    const float64 progress = ComputeTransitionProgress(nowNanoseconds,
                                                                       slotTransition.StartTimeNanoseconds,
                                                                       slotTransition.DurationNanoseconds);
                    if (progress >= 1.0)
                    {
                        currentBounds = slotTransition.TargetBounds;
                        slotTransition = {};
                        ++state.Stats.CompletedAnimations;
                    }
                    else
                    {
                        currentBounds =
                            InterpolateRect(slotTransition.StartBounds, slotTransition.TargetBounds, progress);
                        isAnimating = true;
                    }
                }
            }
            else
            {
                // Recycled or freshly entered slot carries only the new row's exact geometry.
                slotTransition = {};
            }

            state.Slots[newCount] =
            {
                .SlotIndex = newCount,
                .RowIndex = rowIndex,
                .RowId = row.Id,
                .SectionId = state.RowSectionIds[rowIndex],
                .Bounds = currentBounds,
                .TargetBounds = targetBounds,
                .Clip = viewportClip,
                .IsVisible = isVisible,
                .IsEnabled = row.IsEnabled,
                .IsFocusable = row.IsFocusable,
                .IsFocused = row.Id == state.FocusedRowId,
                .IsAnimating = isAnimating,
                .WasRecycled = wasRecycled,
                .DidReuseLayout = didReuse,
                .CachedHeight = evaluatedHeight,
            };
            ++newCount;
            ++rowIndex;
        }
    }

    // Any prior transition whose owner did not survive into the new slot pool is discarded.
    for (usize index = 0; index < state.PreviousVisibleSlotCount; ++index)
    {
        if (state.PreviousTransitions[index].IsActive == true)
        {
            ++state.Stats.DiscardedAnimations;
            state.PreviousTransitions[index] = {};
        }
    }

    state.VisibleSlotCount = newCount;
    state.IsDataDirty = false;
    state.IsLayoutDirty = false;

    uint64 activeAnimations = 0;
    for (usize index = 0; index < state.VisibleSlotCount; ++index)
    {
        if (state.Slots[index].IsAnimating == true)
        {
            ++activeAnimations;
        }
    }
    state.Stats.ActiveAnimations = activeAnimations;
    state.Stats.VisibleSlots = state.VisibleSlotCount;

    if (state.DidSlotsChange() == true)
    {
        ++state.Revisions.Paint;
    }
    state.HasPreviousUpdate = true;
    return Status::Ok;
}

Status VirtualList::PopulateElements(WidgetId rootId, std::span<Element> outElements, usize& outCount) const noexcept
{
    if (mStateOrNull == nullptr)
    {
        return Status::InvalidState;
    }
    if (rootId == 0)
    {
        return Status::InvalidDescription;
    }
    const State& state = *mStateOrNull;
    const usize required = state.VisibleSlotCount + 1;
    if (outElements.size() < required)
    {
        return Status::CapacityExceeded;
    }
    Element root;
    root.Id = rootId;
    root.Parent = kRoot;
    root.Placement.Width = {state.Options.ViewportWidth, Unit::Pixels};
    root.Placement.Height = {state.Options.ViewportHeight, Unit::Pixels};
    root.SemanticRole = Role::Group;
    root.ClipChildren = true;
    root.ScrollOffset = 0.0f;
    root.ScrollMaximum = 0.0f;
    outElements[0] = root;

    for (usize index = 0; index < state.VisibleSlotCount; ++index)
    {
        const VisibleSlot& slot = state.Slots[index];
        Element item;
        item.Id = slot.RowId;
        item.Parent = 0;
        item.Placement.OffsetX = slot.Bounds.X;
        item.Placement.OffsetY = slot.Bounds.Y;
        item.Placement.Width = {slot.Bounds.Width, Unit::Pixels};
        item.Placement.Height = {slot.Bounds.Height, Unit::Pixels};
        item.SemanticRole = slot.IsFocusable == true ? Role::Button : Role::Text;
        item.Visible = slot.IsVisible;
        item.Enabled = slot.IsEnabled;
        item.ClipChildren = true;
        item.Fill = slot.IsFocused == true ? DEFAULT_FOCUSED_ROW_COLOR : DEFAULT_ROW_COLOR;
        outElements[index + 1] = item;
    }
    outCount = required;
    return Status::Ok;
}

std::span<const VisibleSlot> VirtualList::GetVisibleSlots() const noexcept
{
    if (mStateOrNull == nullptr)
    {
        return {};
    }
    return {mStateOrNull->Slots.GetData(), mStateOrNull->VisibleSlotCount};
}

std::span<const SectionSnapshot> VirtualList::GetSections() const noexcept
{
    if (mStateOrNull == nullptr)
    {
        return {};
    }
    return {mStateOrNull->SectionViews.GetData(), mStateOrNull->SectionCount};
}

float32 VirtualList::GetScrollOffset() const noexcept
{
    return mStateOrNull == nullptr ? 0.0f : static_cast<float32>(mStateOrNull->ScrollOffset);
}

float32 VirtualList::GetScrollMaximum() const noexcept
{
    return mStateOrNull == nullptr ? 0.0f : static_cast<float32>(mStateOrNull->GetScrollMaximum());
}

float32 VirtualList::GetContentHeight() const noexcept
{
    return mStateOrNull == nullptr ? 0.0f : static_cast<float32>(mStateOrNull->GetTotalHeight());
}

float64 VirtualList::GetKineticVelocity() const noexcept
{
    return mStateOrNull == nullptr ? 0.0 : mStateOrNull->KineticVelocity;
}

WidgetId VirtualList::GetFocusedRow() const noexcept
{
    return mStateOrNull == nullptr ? 0 : mStateOrNull->FocusedRowId;
}

WidgetId VirtualList::GetAnchoredRow() const noexcept
{
    return mStateOrNull == nullptr ? 0 : mStateOrNull->AnchoredRowId;
}

WidgetId VirtualList::GetAnchoredSection() const noexcept
{
    return mStateOrNull == nullptr ? 0 : mStateOrNull->AnchoredSectionId;
}

VirtualListRevisions VirtualList::GetRevisions() const noexcept
{
    return mStateOrNull == nullptr ? VirtualListRevisions{} : mStateOrNull->Revisions;
}

VirtualListMemory VirtualList::GetMemoryReport() const noexcept
{
    if (mStateOrNull == nullptr)
    {
        return {};
    }
    const State& state = *mStateOrNull;
    VirtualListMemory report;
    report.SharedCacheCapacity = state.Config.MaxSharedCacheEntries;
    report.SharedCacheBytes = state.Config.MaxSharedCacheEntries * sizeof(CacheEntry);
    for (usize index = 0; index < state.Config.MaxSharedCacheEntries; ++index)
    {
        if (state.Cache[index].IsOccupied == true)
        {
            ++report.SharedCacheEntries;
        }
    }
    report.RowCount = state.RowCount;
    report.PerRowStateBytes = state.Config.MaxRows * (sizeof(ListRow) + sizeof(WidgetId)) +
                              (state.Config.MaxRows + 1) * sizeof(float64) +
                              state.IdHashTable.GetSize() * sizeof(WidgetId);
    report.VisibleSlotCapacity = state.Config.MaxVisibleSlots;
    report.VisibleSlotBytes = state.Config.MaxVisibleSlots * (sizeof(VisibleSlot) * 2 + sizeof(ActiveTransition) * 2);
    report.SectionCount = state.SectionCount;
    report.SectionMetadataBytes = state.Config.MaxSections * (sizeof(SectionStorage) + sizeof(SectionSnapshot));
    report.TotalRetainedBytes =
        report.SharedCacheBytes + report.PerRowStateBytes + report.VisibleSlotBytes + report.SectionMetadataBytes;
    return report;
}

VirtualListStats VirtualList::GetStats() const noexcept
{
    return mStateOrNull == nullptr ? VirtualListStats{} : mStateOrNull->Stats;
}

SectionOverviewState VirtualList::GetOverviewState() const noexcept
{
    if (mStateOrNull == nullptr)
    {
        return {};
    }
    const State& state = *mStateOrNull;
    return
    {
        .IsActive = state.IsOverviewActive,
        .AnchorSectionId = state.AnchoredSectionId,
        .AnchorRowId = state.AnchoredRowId,
        .FocusedRowId = state.FocusedRowId,
    };
}

float32 VirtualList::GetRowOffset(usize rowIndex) const noexcept
{
    if (mStateOrNull == nullptr || rowIndex >= mStateOrNull->RowCount)
    {
        return 0.0f;
    }
    return static_cast<float32>(mStateOrNull->GetRowTopOffset(rowIndex));
}

usize VirtualList::GetRowCount() const noexcept
{
    return mStateOrNull == nullptr ? 0 : mStateOrNull->RowCount;
}

usize VirtualList::FindRowIndex(WidgetId id) const noexcept
{
    return mStateOrNull == nullptr ? kRoot : mStateOrNull->FindRowIndex(id);
}
} // namespace ludus::ui
