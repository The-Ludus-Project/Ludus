#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/ui/context.h>

#include <span>

/// @file
/// Virtualized large-list layout, explicit dirty revisions, selective template-layout caching,
/// redraw-interval row reflow transitions, wheel-input conversion, opt-in section boundary
/// slowdown and opt-in fast-traversal section overview for `Ludus::Ui`.
/// Contract and measurements: the "U4 virtualized lists and update scaling" section of
/// docs/architecture/ui.md and docs/architecture/ui-validation.md.

namespace ludus::ui
{
using foundation::float64;
using foundation::int64;

/// Maximum UTF-8 bytes copied for one section label, excluding terminators.
inline constexpr usize MAXIMUM_SECTION_LABEL_BYTES = 128;

/// Browser Platform wheel conversion factor for DOM_DELTA_LINE, matching window_web_bridge.hpp.
inline constexpr float64 WHEEL_PIXELS_PER_LINE = 16.0;

/// Default distance from a section start where opt-in boundary slowdown applies.
inline constexpr float64 DEFAULT_SLOWDOWN_RADIUS_PIXELS = 96.0;
/// Default kinetic speed (logical px/s) above which opt-in boundary slowdown is bypassed.
inline constexpr float64 DEFAULT_SLOWDOWN_BYPASS_SPEED = 1800.0;
/// Default kinetic speed (logical px/s) that enters the opt-in compact section overview.
inline constexpr float64 DEFAULT_OVERVIEW_ENTER_SPEED = 1200.0;
/// Default kinetic speed (logical px/s) below which the opt-in overview returns to normal view.
inline constexpr float64 DEFAULT_OVERVIEW_EXIT_SPEED = 400.0;
/// Default exponential damping rate (1/s) for kinetic coasting.
inline constexpr float64 DEFAULT_KINETIC_FRICTION = 6.0;
/// Default speed (logical px/s) below which kinetic coasting stops.
inline constexpr float64 DEFAULT_KINETIC_STOP_SPEED = 8.0;

/// Browser Platform wheel delta modes matching the DOM WheelEvent.deltaMode contract.
enum class WheelDeltaMode : uint8
{
    Pixels = 0, ///< Delta is already in logical CSS pixels.
    Lines = 1,  ///< Delta is in lines (scaled by WHEEL_PIXELS_PER_LINE).
    Pages = 2,  ///< Delta is in pages (scaled by viewport height in CSS pixels).
};

/// Controls whether row reflow transitions animate over elapsed time or snap immediately.
enum class MotionMode : uint8
{
    Standard, ///< Interpolate surviving row reflows over the configured transition duration.
    Reduced,  ///< Suppress transitions and kinetic coasting; present final layout immediately.
};

/// Stateless linear binding from a logical scroll offset to a visual transition.
/// Sample any number of ranges from one VirtualList::GetScrollOffset() snapshot.
/// The caller owns presentation, including reduced motion and input eligibility.
struct ScrollTransition final
{
    float32 StartOffset = 0; ///< Logical pixels at which progress starts increasing.
    float32 EndOffset = 1;   ///< Logical pixels at which progress reaches one. Must exceed StartOffset.

    /// @param offset Current logical scroll position in pixels.
    /// @return Progress clamped to [0, 1], or zero for a non-finite input or invalid range.
    /// No elapsed time or previous frame is required. Does not mutate the scroll source.
    [[nodiscard]] float32 ComputeProgress(float32 offset) const noexcept;
};

/// Controls whether kinetic scrolling applies an opt-in slowdown around named section boundaries.
enum class BoundarySlowdownMode : uint8
{
    Off,                  ///< Keep baseline kinetic scrolling behavior.
    OptInSectionSlowdown, ///< Apply gentle bounded damping near section boundaries below bypass speed.
};

/// Controls whether a compact section overview activates during fast traversals.
enum class OverviewMode : uint8
{
    Off,                ///< Never activate the section overview automatically.
    OptInFastTraversal, ///< Report the compact overview active while kinetic speed exceeds threshold.
};

/// Capacity limits reserved once during VirtualList::TryInitialize.
struct VirtualListConfig final
{
    usize MaxRows = 0;               ///< Maximum logical rows in the list; must be positive.
    usize MaxVisibleSlots = 0;       ///< Maximum recycled viewport slots; must be positive.
    usize MaxSections = 0;           ///< Maximum named sections; may be zero.
    usize MaxSharedCacheEntries = 0; ///< Maximum cached template-layout entries; may be zero.
};

/// Tuning parameters for layout, scrolling, transitions, boundary slowdown and overview behavior.
struct VirtualListOptions final
{
    float32 ViewportWidth = 0;  ///< Logical available width for rows; finite and nonnegative.
    float32 ViewportHeight = 0; ///< Logical viewport height; finite and nonnegative.
    float32 OverscanPixels = 0; ///< Extra logical pixels materialized above and below viewport; nonnegative.
    float32 RowGap = 0;         ///< Logical vertical spacing between adjacent rows; nonnegative.
    uint64 FontRevision = 1;    ///< Caller-owned font/scale revision; changing it invalidates shared layouts.
    MotionMode Motion = MotionMode::Standard; ///< Transition and kinetic-coasting preference.
    int64 TransitionDurationNanoseconds = 0;  ///< Row reflow transition length; zero disables animation.
    BoundarySlowdownMode Slowdown = BoundarySlowdownMode::Off; ///< Opt-in section boundary slowdown mode.
    float64 SlowdownRadiusPixels =
        DEFAULT_SLOWDOWN_RADIUS_PIXELS; ///< Distance from a section start where slowdown applies; nonnegative.
    float64 SlowdownFactor = 0.5;       ///< Speed multiplier inside the slowdown zone, in (0, 1].
    float64 SlowdownBypassSpeed =
        DEFAULT_SLOWDOWN_BYPASS_SPEED;         ///< Speed (px/s) above which traversals pass through unimpeded.
    OverviewMode Overview = OverviewMode::Off; ///< Opt-in fast-traversal compact section overview mode.
    float64 OverviewEnterSpeed = DEFAULT_OVERVIEW_ENTER_SPEED; ///< Speed (px/s) that activates the compact overview.
    float64 OverviewExitSpeed = DEFAULT_OVERVIEW_EXIT_SPEED; ///< Speed (px/s) below which the normal view is restored.
    float64 KineticFriction =
        DEFAULT_KINETIC_FRICTION; ///< Exponential damping rate (1/s) for kinetic coasting; positive.
    float64 KineticStopSpeed = DEFAULT_KINETIC_STOP_SPEED; ///< Speed (px/s) below which kinetic motion settles to zero.
    bool IsSelectiveCacheEnabled = true; ///< When false, bypass shared layout reuse and evaluate every row.
};

/// Caller-supplied description of one logical row in the virtualized list.
struct ListRow final
{
    WidgetId Id = 0;            ///< Nonzero persistent row/action identity.
    uint64 ContentRevision = 0; ///< Revision of this row's label/content inputs.
    uint64 TemplateKey = 0;     ///< Nonzero key for shared template layout caching; zero disables sharing.
    float32 Height = 0;         ///< Measured logical row height in pixels; finite and positive.
    float32 AvailableWidth = 0; ///< Optional per-row width override; zero inherits ViewportWidth.
    bool IsEnabled = true;      ///< Whether the row can activate or receive focus.
    bool IsFocusable = true;    ///< Whether keyboard/controller navigation may focus this row.
};

/// Caller-supplied named section spanning a contiguous range of rows.
struct ListSection final
{
    WidgetId Id = 0;                            ///< Nonzero stable section identity.
    usize FirstRow = 0;                         ///< Zero-based starting row index.
    usize RowCount = 0;                         ///< Number of contiguous rows in this section; must be positive.
    foundation::BorrowedView<const char> Label; ///< Counted UTF-8 section heading; copied on commit.
};

/// Read-only view of one resolved section, including its live logical offset and extent.
struct SectionSnapshot final
{
    WidgetId Id = 0;     ///< Stable section identity.
    usize FirstRow = 0;  ///< Zero-based starting row index.
    usize RowCount = 0;  ///< Number of rows in this section.
    float32 OffsetY = 0; ///< Logical distance from list top to this section's first row.
    float32 Height = 0;  ///< Total logical height of rows in this section, including internal gaps.
    foundation::BorrowedView<const char> Label; ///< Counted UTF-8 label borrowed from the list snapshot.
};

/// One recycled viewport slot emitted by VirtualList::Update.
struct VisibleSlot final
{
    usize SlotIndex = 0;         ///< Stable index into the bounded slot pool.
    usize RowIndex = 0;          ///< Logical row index occupying this slot.
    WidgetId RowId = 0;          ///< Stable row/action identity currently bound to this slot.
    WidgetId SectionId = 0;      ///< Owning section identity, or zero when unsectioned.
    Rect Bounds;                 ///< Current logical rectangle in viewport coordinates (animated if in flight).
    Rect TargetBounds;           ///< Resting logical rectangle in viewport coordinates.
    Rect Clip;                   ///< Viewport clip rectangle in logical coordinates.
    bool IsVisible = false;      ///< True when the row intersects the viewport clip.
    bool IsEnabled = false;      ///< Effective enabled state of the occupying row.
    bool IsFocusable = false;    ///< Whether the occupying row may receive focus.
    bool IsFocused = false;      ///< True when this slot holds the list's focused row identity.
    bool IsAnimating = false;    ///< True while a surviving row reflow transition is in flight.
    bool WasRecycled = false;    ///< True when this slot changed owner RowId during the last update.
    bool DidReuseLayout = false; ///< True when the last evaluation reused a matching shared cache entry.
    float32 CachedHeight = 0;    ///< Layout height recorded in the shared cache (or evaluated height).
};

/// Explicit monotonic revisions distinguishing data, layout, paint and cache invalidations.
struct VirtualListRevisions final
{
    uint64 Data = 0;   ///< Advances when rows, heights, sections or content revisions change.
    uint64 Layout = 0; ///< Advances when viewport, scroll, font, width or animation inputs change.
    uint64 Paint = 0;  ///< Advances only when emitted visible slot geometry, ownership or focus changes.
    uint64 Cache = 0;  ///< Advances when shared layout cache entries are invalidated or evicted.
};

/// Separate retained memory accounting for shared template cache versus per-row and slot state.
struct VirtualListMemory final
{
    usize SharedCacheBytes = 0;     ///< Retained bytes reserved for the shared template-layout cache.
    usize SharedCacheEntries = 0;   ///< Active entries currently stored in the shared cache.
    usize SharedCacheCapacity = 0;  ///< Configured upper bound on shared cache entries.
    usize PerRowStateBytes = 0;     ///< Retained bytes for logical row descriptors and prefix-sum storage.
    usize RowCount = 0;             ///< Number of logical rows currently stored.
    usize VisibleSlotBytes = 0;     ///< Retained bytes for the recycled slot pool and transition records.
    usize VisibleSlotCapacity = 0;  ///< Configured upper bound on recycled viewport slots.
    usize SectionMetadataBytes = 0; ///< Retained bytes for section metadata and copied heading labels.
    usize SectionCount = 0;         ///< Number of sections currently stored.
    usize TotalRetainedBytes = 0;   ///< Sum of all retained byte categories above.
};

/// Update, invalidation, reuse and animation counters maintained across VirtualList operations.
struct VirtualListStats final
{
    usize TotalRows = 0;             ///< Logical rows currently stored.
    usize VisibleSlots = 0;          ///< Active slots emitted by the last update.
    uint64 LayoutEvaluations = 0;    ///< Row layout evaluations performed (misses or uncached evaluations).
    uint64 CacheHits = 0;            ///< Evaluations satisfied by matching shared cache inputs.
    uint64 CacheMisses = 0;          ///< Evaluations that missed the shared cache and computed fresh output.
    uint64 CacheEvictions = 0;       ///< Shared cache entries evicted to stay within SharedCacheCapacity.
    uint64 Invalidations = 0;        ///< Explicit invalidations triggered by content, font or width changes.
    uint64 RecycledSlots = 0;        ///< Slot assignments that changed RowId.
    uint64 ReusedSlots = 0;          ///< Slot assignments that retained the same RowId.
    uint64 SkippedUpdates = 0;       ///< No-op Update calls that returned without recomputing slots.
    uint64 ActiveAnimations = 0;     ///< Surviving row reflow transitions currently in flight.
    uint64 CompletedAnimations = 0;  ///< Transitions that reached their exact target geometry at/after endpoint.
    uint64 DiscardedAnimations = 0;  ///< Transitions dropped due to recycling, removal or reduced motion.
    uint64 SectionSlowdownSteps = 0; ///< Kinetic steps where opt-in boundary slowdown modified velocity.
};

/// Current state of the optional compact section overview.
struct SectionOverviewState final
{
    bool IsActive = false;        ///< True only when OverviewMode::OptInFastTraversal is active during fast motion.
    WidgetId AnchorSectionId = 0; ///< Section currently anchored at the viewport top.
    WidgetId AnchorRowId = 0;     ///< Row currently anchored at the viewport top.
    WidgetId FocusedRowId = 0;    ///< Preserved focused row identity (overview never clears or activates it).
};

/// Deterministic trace record capturing wheel input conversion, offset clamping and frame index.
struct WheelTraceEntry final
{
    int64 TimestampNanoseconds = 0;               ///< Monotonic input timestamp supplied by the caller.
    float64 RawDelta = 0;                         ///< Original wheel delta in the input's units.
    WheelDeltaMode Mode = WheelDeltaMode::Pixels; ///< Original delta mode.
    float64 CssPixels = 0;                        ///< Normalized delta in logical CSS pixels.
    float32 PreviousOffset = 0;                   ///< Logical scroll offset before applying this input.
    float32 NextOffset = 0;                       ///< Clamped logical scroll offset after applying this input.
    bool WasClamped = false;                      ///< True when clamping restricted the raw displacement.
    uint64 FrameIndex = 0;                        ///< Caller-supplied presented frame index.
};

/// Convert a browser wheel delta to logical CSS pixels using the Platform contract.
/// @param delta Raw wheel delta; nonfinite inputs return zero.
/// @param mode Wheel delta units matching DOM WheelEvent.deltaMode.
/// @param viewportHeightCss Viewport height in logical CSS pixels (used for WheelDeltaMode::Pages).
/// @return Equivalent delta in logical CSS pixels, or zero for nonfinite inputs.
[[nodiscard]] float64
ConvertWheelDeltaToCssPixels(float64 delta, WheelDeltaMode mode, float64 viewportHeightCss) noexcept;

/// New measured height and content revision for VirtualList::TrySetRowHeight.
struct RowHeightUpdate final
{
    float32 Height = 0;         ///< New finite positive logical row height.
    uint64 ContentRevision = 0; ///< New caller-owned content revision for cache invalidation.
};

/// Bounded, zero-allocation-after-initialization virtualized list controller.
///
/// Initialization allocates all row, section, Fenwick prefix-sum, slot-pool, transition and
/// shared-cache buffers once. Subsequent edits, scrolls, kinetic steps, updates and element
/// population allocate nothing. Identity is tracked by WidgetId rather than recycled slot index,
/// so focus, anchoring and reflow transitions never leak across recycled slots.
/// Single owner thread. Returned spans expire on the next mutating call or destruction.
class VirtualList final
{
public:
    /// Construct an uninitialized list without allocation.
    VirtualList() noexcept = default;
    /// Release all owned buffers.
    ~VirtualList() noexcept;
    /// Not copyable: owns bounded storage and returns borrowed views into it.
    VirtualList(const VirtualList&) = delete;
    /// Not copyable: owns bounded storage and returns borrowed views into it.
    VirtualList& operator=(const VirtualList&) = delete;
    /// Not movable: returned spans borrow internal buffers in place.
    VirtualList(VirtualList&&) = delete;
    /// Not movable: returned spans borrow internal buffers in place.
    VirtualList& operator=(VirtualList&&) = delete;

    /// Allocate bounded storage once.
    /// @param config Positive row and visible-slot limits plus optional section and cache capacities.
    /// @return Status::Ok; Status::InvalidState if already initialized; Status::InvalidDescription
    /// for zero row/slot limits; Status::OutOfMemory when allocation fails (retryable).
    [[nodiscard]] Status TryInitialize(const VirtualListConfig& config) noexcept;

    /// Replace the list rows and sections atomically. Failure preserves all previous state.
    /// @param rows Row descriptors in logical order; all IDs must be unique and nonzero, heights positive.
    /// @param sections Contiguous non-overlapping section spans in ascending row order.
    /// @return Status::Ok on commit; Status::InvalidState, Status::CapacityExceeded, Status::DuplicateId,
    /// or Status::InvalidDescription on failure.
    [[nodiscard]] Status TrySetItems(foundation::BorrowedView<const ListRow> rows,
                                     foundation::BorrowedView<const ListSection> sections) noexcept;

    /// Apply new viewport, spacing, font revision, transition, slowdown and overview options.
    /// @return Status::Ok on success; Status::InvalidState or Status::InvalidDescription on invalid inputs.
    [[nodiscard]] Status TrySetOptions(const VirtualListOptions& options) noexcept;

    /// Update one row's measured height and content revision in O(log N) time.
    /// Preserves the visual position of the anchored row when a row above it changes height.
    /// @param rowIndex Zero-based index into the current row list.
    /// @param update New logical height and content revision.
    /// @return Status::Ok on success; Status::InvalidState or Status::InvalidDescription on failure.
    [[nodiscard]] Status TrySetRowHeight(usize rowIndex, RowHeightUpdate update) noexcept;

    /// Update one row's effective available width override (zero inherits ViewportWidth).
    /// Triggers invalidation only for layouts whose width input actually changed.
    [[nodiscard]] Status TrySetRowAvailableWidth(usize rowIndex, float32 availableWidth) noexcept;

    /// Update one row's content revision without changing its height (for example label/text edits).
    /// Invalidates matching shared cache entries for subsequent updates.
    [[nodiscard]] Status TrySetRowContentRevision(usize rowIndex, uint64 newContentRevision) noexcept;

    /// Set the absolute logical scroll offset, clamped to [0, GetScrollMaximum()].
    void SetScrollOffset(float32 offset) noexcept;

    /// Apply a raw browser wheel delta converted through ConvertWheelDeltaToCssPixels.
    /// @param timestampNanoseconds Monotonic timestamp recorded in outTraceOrNull.
    /// @param delta Raw wheel delta.
    /// @param mode Wheel delta mode.
    /// @param frameIndex Caller-supplied presented frame index.
    /// @param outTraceOrNull Optional trace output receiving the conversion and clamping record.
    /// @return Resulting clamped logical scroll offset.
    float32 ApplyWheelScroll(int64 timestampNanoseconds,
                             float64 delta,
                             WheelDeltaMode mode,
                             uint64 frameIndex,
                             WheelTraceEntry* outTraceOrNull = nullptr) noexcept;

    /// Inject kinetic scroll velocity in logical pixels per second (positive scrolls down).
    /// Ignored when MotionMode::Reduced is active.
    void SetKineticVelocity(float64 pixelsPerSecond) noexcept;

    /// Advance kinetic scrolling over one elapsed interval in seconds.
    /// Applies opt-in section boundary slowdown when enabled and speed is below SlowdownBypassSpeed.
    /// Stops immediately when MotionMode::Reduced is active.
    /// @return Resulting clamped logical scroll offset.
    float32 StepKineticScroll(float64 deltaSeconds) noexcept;

    /// Set the focused row by stable WidgetId (zero clears focus).
    /// @return true when cleared or when id names a focusable, enabled row.
    [[nodiscard]] bool TrySetFocusedRow(WidgetId id) noexcept;

    /// Move focus to the previous or next focusable, enabled row in logical order.
    /// @param isForward True advances toward higher row indices; false moves toward lower indices.
    /// @return Resulting focused row ID, or zero if no row is focusable.
    WidgetId MoveFocus(bool isForward) noexcept;

    /// Scroll the minimum amount needed to reveal the specified row inside the viewport.
    /// @return Resulting clamped logical scroll offset.
    float32 RevealRow(WidgetId id) noexcept;

    /// Explicitly anchor the viewport on a row identity and its current offset relative to the viewport top.
    /// @return true if the row exists and was anchored.
    [[nodiscard]] bool TryAnchorRow(WidgetId id) noexcept;

    /// Recompute visible slots, selective cache lookups and redraw-interval transitions at nowNanoseconds.
    /// Returns immediately without recomputation when no input is dirty and no animation is active.
    /// @param nowNanoseconds Monotonic elapsed timestamp supplied by the caller.
    /// @return Status::Ok on success; Status::InvalidState if uninitialized.
    [[nodiscard]] Status Update(int64 nowNanoseconds) noexcept;

    /// Emit Ludus::Ui elements for the currently active visible slots, ready for Context::TrySetDocument.
    /// Element 0 is the root clipping scroll container; elements 1..count are the visible row items.
    /// @param rootId Nonzero WidgetId for the root container element.
    /// @param outElements Caller-owned destination array (must hold at least GetVisibleSlots().size() + 1).
    /// @param outCount Receives the number of elements written.
    /// @return Status::Ok on success; Status::InvalidState, Status::InvalidDescription, or Status::CapacityExceeded.
    [[nodiscard]] Status
    PopulateElements(WidgetId rootId, std::span<Element> outElements, usize& outCount) const noexcept;

    /// Borrow the active visible slots emitted by the last Update.
    [[nodiscard]] std::span<const VisibleSlot> GetVisibleSlots() const noexcept;
    /// Borrow the committed section snapshots with up-to-date offsets and heights.
    [[nodiscard]] std::span<const SectionSnapshot> GetSections() const noexcept;
    /// Current clamped logical scroll offset.
    [[nodiscard]] float32 GetScrollOffset() const noexcept;
    /// Maximum logical scroll offset for the current row heights and viewport height.
    [[nodiscard]] float32 GetScrollMaximum() const noexcept;
    /// Total logical content height, including gaps between rows.
    [[nodiscard]] float32 GetContentHeight() const noexcept;
    /// Current kinetic velocity in logical pixels per second.
    [[nodiscard]] float64 GetKineticVelocity() const noexcept;
    /// Focused row identity, or zero when unfocused.
    [[nodiscard]] WidgetId GetFocusedRow() const noexcept;
    /// Anchored row identity preserved across variable-height edits above it.
    [[nodiscard]] WidgetId GetAnchoredRow() const noexcept;
    /// Anchored section identity owning the anchored row, or zero.
    [[nodiscard]] WidgetId GetAnchoredSection() const noexcept;
    /// Current explicit dirty revisions.
    [[nodiscard]] VirtualListRevisions GetRevisions() const noexcept;
    /// Current separate retained-memory report.
    [[nodiscard]] VirtualListMemory GetMemoryReport() const noexcept;
    /// Current cumulative performance, cache and animation counters.
    [[nodiscard]] VirtualListStats GetStats() const noexcept;
    /// Current compact section overview state.
    [[nodiscard]] SectionOverviewState GetOverviewState() const noexcept;
    /// Logical top offset of the row at rowIndex in O(log N) time (zero if out of range).
    [[nodiscard]] float32 GetRowOffset(usize rowIndex) const noexcept;
    /// Current number of logical rows in the list.
    [[nodiscard]] usize GetRowCount() const noexcept;
    /// Find a row's logical index by stable WidgetId, or kRoot if absent.
    [[nodiscard]] usize FindRowIndex(WidgetId id) const noexcept;

private:
    struct State;
    State* mStateOrNull = nullptr;
};
} // namespace ludus::ui
