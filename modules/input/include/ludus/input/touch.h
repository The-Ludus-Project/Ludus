#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/input/keyboard_event.h>

namespace ludus::input
{
using foundation::BorrowedView;
using foundation::float32;
using foundation::usize;

/// Maximum simultaneously accepted contacts.
inline constexpr usize TOUCH_CONTACT_CAPACITY = 16;
/// Maximum queued transitions between game steps.
inline constexpr usize TOUCH_PENDING_CAPACITY = 256;

/// Canonical contact transition. Cancellation never confirms an action.
enum class TouchPhase : uint8
{
    Began,     ///< A new contact touched the surface.
    Moved,     ///< A contact changed location.
    Ended,     ///< A contact lifted normally.
    Cancelled, ///< The contact lifetime ended without a normal lift.
};

/// Direct contact kinds. Indirect pointing devices are excluded by adapters.
enum class ContactKind : uint8
{
    Finger, ///< A direct finger contact.
    Stylus, ///< A direct stylus or eraser contact.
};

/// A point in drawable pixels from the top-left edge, with Y increasing down.
struct TouchPosition final
{
    float32 X = 0; ///< Horizontal drawable pixels.
    float32 Y = 0; ///< Vertical drawable pixels.
};

/// Owned adapter input. The caller converts positions before ingestion.
struct TouchRecord final
{
    RecordSource Source = RecordSource::Synthetic; ///< Provenance, never used to sort records.
    TouchPhase Phase = TouchPhase::Began;          ///< Native transition.
    ContactKind Kind = ContactKind::Finger;        ///< Kind established on begin.
    uint64 NativeContactKey = 0;                   ///< Adapter-local identity, stable until lift.
    uint64 SurfaceGeneration = 0;                  ///< Current nonzero input geometry generation.
    TouchPosition PositionPixel{};                 ///< Drawable coordinates, without inset offsets.
    bool HasNativeTime = false;                    ///< Whether NativeTimeNanoseconds is available.
    uint64 NativeTimeNanoseconds = 0;              ///< Diagnostic OS clock timestamp.
};

/// Process-local contact lifetime ID. Zero means no contact.
using TouchId = uint64;

/// Ordered transition after native identity has been resolved.
struct TouchEvent final
{
    TouchId Id = 0;                                ///< Stable until this contact ends.
    TouchPhase Phase = TouchPhase::Began;          ///< Transition to apply.
    ContactKind Kind = ContactKind::Finger;        ///< Kind at begin.
    TouchPosition PositionPixel{};                 ///< Latest position for the transition.
    TouchPosition StartPixel{};                    ///< Position at begin.
    RecordSource Source = RecordSource::Synthetic; ///< Record provenance.
    bool HasNativeTime = false;                    ///< Whether the native time is available.
    uint64 NativeTimeNanoseconds = 0;              ///< Diagnostic OS clock timestamp.
};

/// Held state and accumulated flags for a contact in the most recent step.
struct TouchState final
{
    TouchId Id = 0;                         ///< Contact identity.
    ContactKind Kind = ContactKind::Finger; ///< Kind at begin.
    TouchPosition PositionPixel{};          ///< Latest drawable position.
    TouchPosition StartPixel{};             ///< Position at begin.
    bool IsDown = false;                    ///< Whether the contact is held at the end of the step.
    bool HasBegun = false;                  ///< A begin occurred in the step.
    bool HasEnded = false;                  ///< A normal end occurred in the step.
    bool HasCancelled = false;              ///< A cancellation occurred in the step.
};

/// Outcome of attempting to queue a touch transition.
enum class TouchIngestStatus : uint8
{
    Accepted,          ///< Transition queued or coalesced.
    RejectedInvalid,   ///< Invalid data, stale geometry or unknown native contact.
    RejectedCapacity,  ///< All contact slots are occupied or this contact is suppressed.
    RecoveredWithLoss, ///< Pending records dropped and published contacts scheduled for cancellation.
    IdExhausted,       ///< Contact ID space is exhausted and contacts were reset.
};

/// Bounded, allocation-free reducer for the game loop thread.
/// Keep one instance for the process if contact IDs must span host recreation.
/// Ingest and ConsumeStep must run on the same thread as RequestReset.
class TouchReducer final
{
public:
    /// Cancels published contacts and drops pending input. Zero disables ingestion.
    /// Always resets, including when the supplied generation is unchanged after focus loss.
    void RequestReset(uint64 generation) noexcept;
    /// Queues one normalized transition. A duplicate begin replaces the old lifetime.
    [[nodiscard]] TouchIngestStatus Ingest(const TouchRecord& record) noexcept;
    /// Publishes a step with a nonzero strictly increasing ID. Rejection preserves the views and queue.
    [[nodiscard]] bool ConsumeStep(uint64 stepId) noexcept;
    /// Ordered events, valid until the next successful ConsumeStep on this reducer.
    [[nodiscard]] BorrowedView<const TouchEvent> GetEvents() const noexcept;
    /// Held and recently ended contacts, valid until the next successful ConsumeStep.
    [[nodiscard]] BorrowedView<const TouchState> GetContacts() const noexcept;
    /// Number of rejected invalid or capacity-limited transitions, including suppressed lifts.
    [[nodiscard]] uint64 GetRejectedCount() const noexcept;
    /// Number of times pending input was dropped because the queue was full.
    [[nodiscard]] uint64 GetLossCount() const noexcept;

private:
    /// @cond INTERNAL
    struct NativeContact final
    {
        uint64 Key = 0;
        TouchId Id = 0;
        ContactKind Kind = ContactKind::Finger;
        TouchPosition StartPixel{};
    };
    /// @endcond

    void recoverOverflow() noexcept;
    void apply(const TouchEvent& event) noexcept;
    [[nodiscard]] bool enqueue(const TouchEvent& event) noexcept;
    [[nodiscard]] TouchIngestStatus reject(TouchIngestStatus status) noexcept;

    // A step can contain every queued begin plus cancellation of the previous held set.
    static constexpr usize STEP_CAPACITY = TOUCH_PENDING_CAPACITY + TOUCH_CONTACT_CAPACITY;
    foundation::core::StaticArray<NativeContact, TOUCH_CONTACT_CAPACITY> mNative{};
    foundation::core::StaticArray<uint64, TOUCH_PENDING_CAPACITY> mSuppressed{};
    foundation::core::StaticArray<TouchEvent, TOUCH_PENDING_CAPACITY> mPending{};
    foundation::core::StaticArray<TouchEvent, STEP_CAPACITY> mEvents{};
    foundation::core::StaticArray<TouchState, STEP_CAPACITY> mContacts{};
    usize mSuppressedCount = 0;
    usize mPendingCount = 0;
    usize mEventCount = 0;
    usize mContactCount = 0;
    uint64 mGeneration = 0;
    uint64 mLastStep = 0;
    TouchId mLastId = 0;
    uint64 mRejected = 0;
    uint64 mLoss = 0;
    bool mShouldCancel = false;
    bool mHasSuppressionOverflow = false;
};
} // namespace ludus::input
