#pragma once

#include "play_runtime.hpp"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/time/time.hpp>
#include <ludus/input/touch.h>
#include <ludus/input/touch_actions.h>

namespace ludus::mobile
{
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using input::TouchPosition;
using input::TouchRectangle;

struct PlayGeometry final
{
    float32 WidthPixel = 0;
    float32 HeightPixel = 0;
    float32 Scale = 1;
    float32 LeftInsetPixel = 0;
    float32 TopInsetPixel = 0;
    float32 RightInsetPixel = 0;
    float32 BottomInsetPixel = 0;
    uint64 Surface = 0;

    [[nodiscard]] bool operator==(const PlayGeometry& other) const noexcept = default;
};

// One fixed-size trace schema for native receipt, canonical events, actions,
// geometry, game effects, and the first GPU submission carrying each result.
struct PlayRecord final
{
    const char* Name;
    uint64 Generation = 0;
    uint64 Step = 0;
    uint64 Contact = 0;
    uint64 Value = 0;
    uint64 TimeNanoseconds = 0;
    TouchPosition PositionPixel{};
    float32 Scale = 0;
    uint32 Detail = 0;
};

void WritePlayRecord(const PlayRecord& record) noexcept;
using ReportPlay = void (*)(const PlayRecord&) noexcept;
using StartPlayAudio = audio::Status (*)(PlayAudio& inoutAudio, const PlayStorage& storage) noexcept;

struct PlayStudy final
{
    bool HasDrag = false;
    bool HasDisplayDelay = false;
    bool HasContactCues = false;
    bool HasLargerCollectRegion = false;
};

[[nodiscard]] PlayStudy GetBuildStudy() noexcept;

class PlaySession final
{
public:
    explicit PlaySession(ReportPlay report, PlayStudy study = {}, audio::Mode mode = audio::Mode::Device) noexcept;
    PlaySession(ReportPlay report, PlayStudy study, audio::Mode mode, StartPlayAudio start) noexcept;
    [[nodiscard]] bool Open(const filesystem::ProviderHandle& package, PlayRoots roots) noexcept;
    [[nodiscard]] bool IsReady() const noexcept;
    void SetGeometry(const PlayGeometry& geometry) noexcept;
    void Suspend() noexcept;
    void SetAudioPermission(bool canPlay, bool hasRouteChange = false) noexcept;
    void RaiseMemoryPressure(MemoryPressure level) noexcept;
    [[nodiscard]] std::string_view GetCaption() const noexcept;
    void CancelContacts() noexcept;
    void Ingest(input::TouchRecord record, uint32 nativePointerIndex = 0) noexcept;
    void Advance(uint64 steps) noexcept;
    [[nodiscard]] const presentation::PlayFrame& BuildFrame() noexcept;
    [[nodiscard]] uint64 GetGeneration() const noexcept;
    void ReportSubmission(uint64 revision) noexcept;

private:
    enum class AudioRecovery : foundation::uint8
    {
        None,
        AfterFirstFrame,
        NextFrame,
        OnCollect,
    };

    void startAudio(AudioRecovery onDeviceError) noexcept;
    void stopAudio() noexcept;
    void resetLayout() noexcept;
    void consume() noexcept;
    void rebuildLayout() noexcept;
    void collect(uint32 count) noexcept;
    void trackDrag(const input::TouchEvent& event, uint64 consumedAt) noexcept;
    void writeSave() noexcept;
    void drawContactCues() noexcept;
    void drawControls() noexcept;
    void drawRoute() noexcept;

    enum Control : foundation::uint8
    {
        Move,
        Collect,
        Save,
        Drag,
        ControlCount,
    };

    struct DelayedFrame final
    {
        presentation::PlayFrame Frame{};
        uint64 BuiltAt = 0;
    };

    static constexpr foundation::usize DELAYED_FRAME_CAPACITY = 16;

    ReportPlay mReport;
    PlayStudy mStudy;
    PlayStorage mStorage{};
    PlayCaptions mCaptions;
    PlayAudio mAudio;
    MemoryPressure mPendingPressure = MemoryPressure::None;
    bool mCanPlayAudio = false;
    StartPlayAudio mStartAudio;
    AudioRecovery mRecovery = AudioRecovery::None;
    bool mHasCollected = false;
    PlayScene mScene{};
    input::TouchReducer mTouches{};
    input::TouchActions mActions{};
    foundation::core::StaticArray<input::TouchActionRegion, ControlCount> mRegions{};
    presentation::PlayFrame mFrame{};
    foundation::core::StaticArray<DelayedFrame, DELAYED_FRAME_CAPACITY> mDelayed{};
    DelayedFrame mDisplayed{};
    foundation::usize mDelayedHead = 0;
    foundation::usize mDelayedCount = 0;
    uint64 mFrameBuiltAt = 0;
    PlayGeometry mGeometry{};
    TouchRectangle mSafe{};
    TouchRectangle mTarget{};
    TouchRectangle mCollectVisualBounds{};
    TouchPosition mDragPixel{};
    TouchPosition mAcceptedPixel{};
    input::TouchId mDragOwner = 0;
    uint64 mDragBeganAt = 0;
    uint64 mTargetEnteredAt = 0;
    uint64 mCueTime = 0;
    float32 mProgress = 0;
    uint32 mScore = 0;
    uint64 mGeneration = 0;
    uint64 mStep = 0;
    uint64 mRevision = 0;
    uint64 mSubmittedRevision = 0;
    bool mIsReady = false;
    bool mHasLayout = false;
    bool mHasSaveAcknowledgment = false;
    bool mHasSaveError = false;
    bool mCanWrite = true;
};
} // namespace ludus::mobile
