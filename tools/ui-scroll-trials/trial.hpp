#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/ui/virtual_list.hpp>

#include "representative_menu.hpp"

namespace trials
{
using namespace ludus::ui;
using namespace ludus::ui::fixture;
using ludus::foundation::StaticArray;

enum class Condition : uint8
{
    Trace,
    Baseline,
    Slowdown,
    Overview
};

struct Task final
{
    usize Start;
    usize Target;
};

/// One wheel event as the host received it.
struct WheelInput final
{
    /// The event's own timestamp.
    float64 Milliseconds;
    float64 RawDelta;
    /// The host's unit code for RawDelta; 0 is pixels.
    int Unit;
    /// The delta that Platform converted to logical pixels.
    float64 Pixels;
};

inline constexpr usize TASK_COUNT = 4;
inline constexpr usize GRAPHICS = 3;
inline constexpr usize HUD = 4;
inline constexpr usize PRIVACY = 6;
inline constexpr usize SYSTEM = 7;
inline constexpr StaticArray<Task, TASK_COUNT> TASKS{Task{2, GRAPHICS},
                                                     Task{HUD, GRAPHICS},
                                                     Task{0, PRIVACY},
                                                     Task{SYSTEM, 1}};
inline constexpr char HEADER[] =
    "kind,frame,elapsed_ms,input_ms,raw_y,unit,logical_px,previous_px,offset_px,clamped,velocity_px_s,"
    "slowdown_steps,overview,anchor_id,target_px,retained_bytes,update_us\n";
inline constexpr usize FIELD_COUNT = 17;
using Sample = StaticArray<float64, FIELD_COUNT>;

class Trial final
{
public:
    bool Start(Condition condition, usize task) noexcept;
    Sample Scroll(const WheelInput& input) noexcept;
    bool PrepareFrame(Sample& outFrame) noexcept;
    template <typename Draw>
    void DrawRows(Draw draw) const noexcept
    {
        const SectionOverviewState overview = mList.GetOverviewState();
        if (overview.IsActive == true)
        {
            constexpr float32 HEIGHT = VIEWPORT_HEIGHT / SECTION_COUNT;
            for (usize index = 0; index < SECTION_COUNT; ++index)
            {
                draw(LABELS[index],
                     0,
                     static_cast<float32>(index) * HEIGHT,
                     HEIGHT,
                     overview.AnchorSectionId == FIRST_SECTION_ID + index ? 1 : 0);
            }
        }
        else
        {
            for (const VisibleSlot& slot : mList.GetVisibleSlots())
            {
                draw(LABELS[slot.RowIndex / ROWS_PER_SECTION],
                     slot.RowIndex % ROWS_PER_SECTION + 1,
                     slot.Bounds.Y,
                     slot.Bounds.Height,
                     slot.RowIndex % ROWS_PER_SECTION == 0 ? 1 : 0);
            }
        }
    }

private:
    [[nodiscard]] Sample
    measure(bool isFrame, uint64 now, const WheelTraceEntry& trace, int unit, float64 updateTime) const noexcept;
    void advance(uint64 now) noexcept;

    VirtualList mList;
    bool mIsDirect = true;
    uint64 mStart = 0;
    uint64 mLast = 0;
    uint64 mFrame = 0;
    uint64 mInitialSteps = 0;
    float32 mTarget = 0;
};
} // namespace trials
