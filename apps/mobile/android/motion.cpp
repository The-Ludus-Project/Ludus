#include "motion.hpp"

namespace ludus::mobile
{
namespace
{
using foundation::uint32;
using foundation::uint64;
using input::ContactKind;
using input::TouchPhase;

void AddPointer(const GameActivityMotionEvent& event, uint32 index, TouchPhase phase, MotionBatch& inoutBatch) noexcept
{
    const GameActivityPointerAxes& pointer = event.pointers[index];
    const int tool = GameActivityPointerAxes_getToolType(&pointer);
    const uint64 nativeTimeNanoseconds = event.eventTime > 0 ? static_cast<uint64>(event.eventTime) : 0;
    MotionPointer& entry = inoutBatch.Pointers[inoutBatch.Count++];
    entry.Index = index;
    entry.Tool = tool;
    entry.IsTouch = tool == AMOTION_EVENT_TOOL_TYPE_FINGER || tool == AMOTION_EVENT_TOOL_TYPE_STYLUS ||
                    tool == AMOTION_EVENT_TOOL_TYPE_ERASER;
    // GameActivity gives this SurfaceView's local positions in pixels. Use the
    // pointer index only to fetch its record, never as the stable native key.
    entry.Record =
    {
        .Source = input::RecordSource::Native,
        .Phase = phase,
        .Kind = tool == AMOTION_EVENT_TOOL_TYPE_FINGER ? ContactKind::Finger : ContactKind::Stylus,
        .NativeContactKey = static_cast<uint64>(pointer.id),
        .PositionPixel = {GameActivityPointerAxes_getX(&pointer), GameActivityPointerAxes_getY(&pointer)},
        .HasNativeTime = nativeTimeNanoseconds != 0,
        .NativeTimeNanoseconds = nativeTimeNanoseconds,
    };
}
} // namespace

// Thanks to Android's MotionEvent documentation, “Pointers”: the remaining
// contact's array index may change when another lifts; its ID stays stable.
// https://developer.android.com/reference/android/view/MotionEvent
MotionResult TranslateMotion(const GameActivityMotionEvent& event, MotionBatch& outBatch) noexcept
{
    outBatch.Count = 0;
    const uint32 count = event.pointerCount;
    if (count > GAMEACTIVITY_MAX_NUM_POINTERS_IN_MOTION_EVENT)
    {
        return MotionResult::Oversized;
    }
    const int action = event.action & AMOTION_EVENT_ACTION_MASK;
    if (action == AMOTION_EVENT_ACTION_CANCEL && count == 0)
    {
        return MotionResult::AllCancelled;
    }
    if (action == AMOTION_EVENT_ACTION_MOVE || action == AMOTION_EVENT_ACTION_CANCEL)
    {
        const TouchPhase phase = action == AMOTION_EVENT_ACTION_MOVE ? TouchPhase::Moved : TouchPhase::Cancelled;
        for (uint32 index = 0; index < count; ++index)
        {
            AddPointer(event, index, phase, outBatch);
        }
    }
    else if (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_UP ||
             action == AMOTION_EVENT_ACTION_POINTER_DOWN || action == AMOTION_EVENT_ACTION_POINTER_UP)
    {
        const uint32 index = static_cast<uint32>((event.action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                                 AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
        if (index < count)
        {
            const bool hasBegun = action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN;
            // MotionEvent.FLAG_CANCELED marks an individual cancelled pointer-up on recent Android versions.
            constexpr int CANCELLED_POINTER_FLAG = 0x20;
            const TouchPhase ending =
                (event.flags & CANCELLED_POINTER_FLAG) != 0 ? TouchPhase::Cancelled : TouchPhase::Ended;
            AddPointer(event, index, hasBegun == true ? TouchPhase::Began : ending, outBatch);
        }
    }
    return MotionResult::Pointers;
}
} // namespace ludus::mobile
