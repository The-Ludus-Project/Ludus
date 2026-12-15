#include "play_session.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::mobile
{
namespace
{
using foundation::usize;
using foundation::math::Max;
using foundation::math::Min;

constexpr float32 CONTROL_MINIMUM_PIXEL = 8;
constexpr float32 CONTROL_HEIGHT_LOGICAL = 68;
constexpr float32 CONTROL_GAP_LOGICAL = 10;
constexpr float32 HUD_PADDING_LOGICAL = 12;
constexpr float32 CONTROL_WIDTH_FRACTION = 0.28F;
constexpr float32 CONTROL_HEIGHT_FRACTION = 0.22F;
constexpr float32 ROUTE_START = 0.13F;
constexpr float32 ROUTE_END = 0.87F;
constexpr float32 ROUTE_HEIGHT_FRACTION = 0.38F;
constexpr float32 ROUTE_HALF_THICKNESS = 3;
constexpr float32 TARGET_RADIUS_FRACTION = 0.085F;
constexpr float32 HUD_ICON_FRACTION = 0.56F;
constexpr float32 SCORE_TOP_FRACTION = 0.12F;
constexpr float32 CONTROL_GAP_FRACTION = 0.05F;
constexpr float32 HUD_PADDING_FRACTION = 0.04F;
constexpr float32 SCORE_PIP_WIDTH_FRACTION = 0.1F;
constexpr usize SCORE_PIP_COUNT = 5;
constexpr float32 PIP_WIDTH_LOGICAL = 13;
constexpr float32 PIP_GAP_LOGICAL = 4;

constexpr uint32 TRACK_COLOR = 0xFF846852;
constexpr uint32 INACTIVE_COLOR = 0xFF69482B;
constexpr uint32 CAPTURED_COLOR = 0xFF9B6640;
constexpr uint32 WAITING_COLOR = 0xFF786049;
constexpr uint32 ACTION_COLOR = 0xFFD88936;
constexpr uint32 ACCEPTED_COLOR = 0xFF78C133;
constexpr uint32 ERROR_COLOR = 0xFF5244E0;
constexpr float32 DRAG_CUE_FRACTION = 0.055F;
constexpr float32 COLLECT_HIT_HEIGHT_GROWTH = 0.35F;
constexpr float32 CONTACT_CUE_HALF_LOGICAL = 5;
constexpr uint64 DISPLAY_DELAY_MILLISECONDS = 50;
constexpr uint64 CONTACT_ACCEPTANCE_MILLISECONDS = 350;
constexpr uint32 CONTACT_CUE_COLOR = 0xFFE7C968;
constexpr uint32 ICON_COLOR = 0xFFF4F5F0;

uint64 GetTime() noexcept
{
    return foundation::time::Now().Nanoseconds;
}

presentation::PlayVertex
MakeVertex(const PlayGeometry& geometry, float32 xPixel, float32 yPixel, float32 u = 0, float32 v = 0) noexcept
{
    return {2 * (xPixel / geometry.WidthPixel) - 1, 2 * (yPixel / geometry.HeightPixel) - 1, u, v};
}

presentation::PlayDraw& AddDraw(presentation::PlayFrame& outFrame, uint32 vertexCount) noexcept
{
    LUDUS_ASSERT(outFrame.DrawCount < outFrame.Draws.GetSize());
    presentation::PlayDraw& draw = outFrame.Draws[outFrame.DrawCount++];
    draw.VertexCount = vertexCount;
    return draw;
}

void AddRectangle(presentation::PlayFrame& outFrame,
                  const PlayGeometry& geometry,
                  TouchRectangle bounds,
                  uint32 color) noexcept
{
    presentation::PlayDraw& draw = AddDraw(outFrame, presentation::PLAY_VERTEX_CAPACITY);
    draw.Constants.Texels.Fill(color);
    const presentation::PlayVertex topLeft = MakeVertex(geometry, bounds.Left, bounds.Top);
    const presentation::PlayVertex topRight = MakeVertex(geometry, bounds.Right, bounds.Top);
    const presentation::PlayVertex bottomLeft = MakeVertex(geometry, bounds.Left, bounds.Bottom);
    const presentation::PlayVertex bottomRight = MakeVertex(geometry, bounds.Right, bounds.Bottom);
    draw.Constants.Vertices = {topLeft, topRight, bottomRight, topLeft, bottomRight, bottomLeft};
}
} // namespace

PlayStudy GetBuildStudy() noexcept
{
    return {LUDUS_MOBILE_PLAY_DRAG != 0,
            LUDUS_MOBILE_PLAY_DELAY != 0,
            LUDUS_MOBILE_PLAY_CONTACT_CUES != 0,
            LUDUS_MOBILE_PLAY_LARGER_COLLECT != 0};
}

PlaySession::PlaySession(ReportPlay report, PlayStudy study, audio::Mode mode) noexcept
    : PlaySession(report, study, mode, [](PlayAudio& inoutAudio, const PlayStorage& storage) noexcept {
          return inoutAudio.Start(storage);
      })
{
}

PlaySession::PlaySession(ReportPlay report, PlayStudy study, audio::Mode mode, StartPlayAudio start) noexcept
    : mReport(report), mStudy(study), mAudio(mode), mStartAudio(start)
{
    LUDUS_ASSERT(report != nullptr);
    LUDUS_ASSERT(start != nullptr);
}

bool PlaySession::Open(const filesystem::ProviderHandle& package, PlayRoots roots) noexcept
{
    if (mIsReady == true)
    {
        return false;
    }
    const filesystem::Result mounted = mStorage.Mount(package, roots);
    const filesystem::Result loaded = mounted.Succeeded() == true ? mStorage.LoadScene(mScene) : mounted;
    if (loaded.Succeeded() == false)
    {
        mReport({"content-error", 0, 0, 0, 0, GetTime(), {}, 0, static_cast<uint32>(loaded.Code)});
        return false;
    }
    if (mCaptions.Load(mStorage) == false)
    {
        mReport({"catalog-job-error", 0, 0, 0, 0, GetTime()});
        return false;
    }
    mReport({"route-ready", 0, 0, 0, 0, GetTime()});
    const filesystem::Result restored = mStorage.LoadScore(mScore);
    mCanWrite = restored.Succeeded() == true || restored.Code == filesystem::Status::NotFound;
    mHasSaveAcknowledgment = restored.Succeeded();
    mHasSaveError = mCanWrite == false;
    mReport({mHasSaveAcknowledgment == true ? "loaded" : (mCanWrite == true ? "new-game" : "save-read-error"),
             0,
             0,
             0,
             mScore,
             GetTime(),
             {},
             0,
             static_cast<uint32>(restored.Code)});
    mIsReady = true;
    if (mStudy.HasDisplayDelay == true)
    {
        mReport({"display-delay-enabled", 0, 0, 0, DISPLAY_DELAY_MILLISECONDS, GetTime()});
    }
    return true;
}

bool PlaySession::IsReady() const noexcept
{
    return mIsReady;
}

std::string_view PlaySession::GetCaption() const noexcept
{
    if (mHasSaveError == true)
    {
        return mCaptions.GetText(mCanWrite == true ? Caption::Retry : Caption::Preserved);
    }
    if (mProgress >= mScene.CollectThreshold)
    {
        return mCaptions.GetText(Caption::Collect);
    }
    if (mHasCollected == true)
    {
        return mCaptions.GetText(Caption::Save);
    }
    return mCaptions.GetText(mHasSaveAcknowledgment == true ? Caption::Saved : Caption::Move);
}

void PlaySession::startAudio(AudioRecovery onDeviceError) noexcept
{
    const audio::Status result = mStartAudio(mAudio, mStorage);
    mRecovery = result == audio::Status::DeviceError ? onDeviceError : AudioRecovery::None;
    mReport({result == audio::Status::Ok ? "audio-ready" : "audio-error",
             mGeneration,
             mStep,
             0,
             0,
             GetTime(),
             {},
             0,
             static_cast<uint32>(result)});
}

void PlaySession::stopAudio() noexcept
{
    if (mAudio.IsReady() == true)
    {
        mAudio.Stop();
        mReport({"audio-stopped", mGeneration, mStep, 0, 0, GetTime()});
    }
}

void PlaySession::SetAudioPermission(bool canPlay, bool hasRouteChange) noexcept
{
    canPlay = canPlay == true && mIsReady == true;
    if (hasRouteChange == true)
    {
        mReport({"audio-route", mGeneration, mStep, 0, 0, GetTime()});
    }
    if (canPlay == mCanPlayAudio && hasRouteChange == false)
    {
        return;
    }
    stopAudio();
    mCanPlayAudio = canPlay;
    mRecovery = canPlay == true ? AudioRecovery::OnCollect : AudioRecovery::None;
    if (canPlay == true && mPendingPressure == MemoryPressure::None)
    {
        // AAudio can disconnect between opening and starting a new stream.
        // Give the route a frame to settle before a single fresh attempt.
        startAudio(AudioRecovery::AfterFirstFrame);
    }
}

void PlaySession::RaiseMemoryPressure(MemoryPressure level) noexcept
{
    if (level > mPendingPressure)
    {
        mPendingPressure = level;
    }
}

void PlaySession::Suspend() noexcept
{
    SetAudioPermission(false);
    resetLayout();
}

void PlaySession::resetLayout() noexcept
{
    if (mHasLayout == true)
    {
        mTouches.RequestReset(0);
        mHasLayout = false;
        consume();
        mDragOwner = 0;
        mCueTime = 0;
        mDelayedHead = 0;
        mDelayedCount = 0;
        mDisplayed = {};
    }
}

void PlaySession::CancelContacts() noexcept
{
    mTouches.RequestReset(mHasLayout == true ? mGeneration : 0);
}

void PlaySession::SetGeometry(const PlayGeometry& geometry) noexcept
{
    if (mIsReady == false || (mHasLayout == true && geometry == mGeometry))
    {
        return;
    }
    resetLayout();
    mGeometry = geometry;
    if (geometry.Surface == 0 || geometry.Scale <= 0 ||
        geometry.WidthPixel - geometry.RightInsetPixel - geometry.LeftInsetPixel < CONTROL_MINIMUM_PIXEL ||
        geometry.HeightPixel - geometry.BottomInsetPixel - geometry.TopInsetPixel < CONTROL_MINIMUM_PIXEL)
    {
        return;
    }
    if (foundation::TryAdd(mGeneration, uint64{1}, mGeneration) == false)
    {
        return;
    }
    rebuildLayout();
    mTouches.RequestReset(mGeneration);
    ++mRevision;
    mReport({"geometry",
             mGeneration,
             mStep,
             0,
             geometry.Surface,
             GetTime(),
             {geometry.WidthPixel, geometry.HeightPixel},
             geometry.Scale});
}

void PlaySession::rebuildLayout() noexcept
{
    mSafe = {mGeometry.LeftInsetPixel,
             mGeometry.TopInsetPixel,
             mGeometry.WidthPixel - mGeometry.RightInsetPixel,
             mGeometry.HeightPixel - mGeometry.BottomInsetPixel};
    const float32 widthPixel = mSafe.Right - mSafe.Left;
    const float32 heightPixel = mSafe.Bottom - mSafe.Top;
    const float32 scale = mGeometry.Scale;
    const float32 gapPixel = Min(CONTROL_GAP_LOGICAL * scale, widthPixel * CONTROL_GAP_FRACTION);
    const float32 paddingPixel = Min(HUD_PADDING_LOGICAL * scale, Min(widthPixel, heightPixel) * HUD_PADDING_FRACTION);
    const float32 controlWidthPixel = widthPixel * CONTROL_WIDTH_FRACTION;
    const float32 bottomPixel = mSafe.Bottom - paddingPixel;
    const float32 topPixel = bottomPixel - Min(CONTROL_HEIGHT_LOGICAL * scale, heightPixel * CONTROL_HEIGHT_FRACTION);
    const float32 leftPixel = mSafe.Left + paddingPixel;
    const float32 rightPixel = mSafe.Right - paddingPixel;
    mRegions[Move].Bounds = {leftPixel, topPixel, leftPixel + controlWidthPixel, bottomPixel};
    mRegions[Collect] = {{rightPixel - controlWidthPixel, topPixel, rightPixel, bottomPixel},
                         input::ActionKind::Button,
                         true};
    const float32 saveRightPixel = rightPixel - controlWidthPixel - gapPixel;
    mRegions[Save] = {{saveRightPixel - controlWidthPixel, topPixel, saveRightPixel, bottomPixel},
                      input::ActionKind::Button,
                      true};
    mCollectVisualBounds = mRegions[Collect].Bounds;
    if (mStudy.HasLargerCollectRegion == true)
    {
        mRegions[Collect].Bounds.Top = Max(mSafe.Top, topPixel - (bottomPixel - topPixel) * COLLECT_HIT_HEIGHT_GROWTH);
    }
    const float32 trackYPixel = mSafe.Top + heightPixel * ROUTE_HEIGHT_FRACTION;
    const float32 targetXPixel = mSafe.Left + widthPixel * ROUTE_END;
    const float32 targetRadiusPixel = Min(widthPixel, heightPixel) * TARGET_RADIUS_FRACTION;
    mTarget = {targetXPixel - targetRadiusPixel,
               trackYPixel - targetRadiusPixel,
               targetXPixel + targetRadiusPixel,
               trackYPixel + targetRadiusPixel};
    mRegions[Drag].Bounds = {mSafe.Left, mTarget.Top, mSafe.Right, mTarget.Bottom};

    const foundation::usize count = mStudy.HasDrag == true ? ControlCount : Drag;
    mHasLayout = mActions.SetRegions({mRegions.GetData(), count});
}

void PlaySession::Ingest(input::TouchRecord record, uint32 nativePointerIndex) noexcept
{
    const uint64 receivedAt = GetTime();
    record.SurfaceGeneration = mGeneration;
    const input::TouchIngestStatus result = mTouches.Ingest(record);
    mReport({"receipt",
             mGeneration,
             mStep,
             record.NativeContactKey,
             record.NativeTimeNanoseconds,
             receivedAt,
             record.PositionPixel,
             mGeometry.Scale,
             static_cast<uint32>(record.Phase)});
    if (nativePointerIndex != 0)
    {
        mReport({"pointer-index", mGeneration, mStep, record.NativeContactKey, nativePointerIndex - 1, GetTime()});
    }
    if (result != input::TouchIngestStatus::Accepted)
    {
        mReport(
            {"touch-rejected", mGeneration, mStep, record.NativeContactKey, static_cast<uint64>(result), GetTime()});
    }
}

void PlaySession::consume() noexcept
{
    if (foundation::TryAdd(mStep, uint64{1}, mStep) == false || mTouches.ConsumeStep(mStep) == false)
    {
        return;
    }
    mActions.BeginStep();
    for (const input::TouchEvent& event : mTouches.GetEvents())
    {
        const uint64 consumedAt = GetTime();
        const foundation::usize previousCollects = mActions.GetConfirmationCount(Collect);
        const foundation::usize previousSaves = mActions.GetConfirmationCount(Save);
        mActions.Apply(event);
        mReport({"touch",
                 mGeneration,
                 mStep,
                 event.Id,
                 event.NativeTimeNanoseconds,
                 consumedAt,
                 event.PositionPixel,
                 mGeometry.Scale,
                 static_cast<uint32>(event.Phase)});
        for (input::ActionId action = 0; action < ControlCount; ++action)
        {
            if (mActions.GetOwner(action) == event.Id && event.Phase == input::TouchPhase::Began)
            {
                mReport({"capture",
                         mGeneration,
                         mStep,
                         event.Id,
                         action,
                         consumedAt,
                         event.PositionPixel,
                         mGeometry.Scale,
                         static_cast<uint32>(event.Kind)});
            }
        }
        if (mStudy.HasDrag == true)
        {
            trackDrag(event, consumedAt);
        }
        if (mActions.GetConfirmationCount(Collect) != previousCollects && mProgress >= mScene.CollectThreshold)
        {
            collect(1);
            mAcceptedPixel = event.PositionPixel;
            mCueTime = consumedAt;
        }
        if (mActions.GetConfirmationCount(Save) != previousSaves)
        {
            writeSave();
        }
    }
}

void PlaySession::collect(uint32 count) noexcept
{
    (void)foundation::TryAdd(mScore, count, mScore);
    mHasCollected = true;
    if (mRecovery == AudioRecovery::OnCollect && mPendingPressure == MemoryPressure::None)
    {
        startAudio(AudioRecovery::None);
    }
    if (mAudio.IsReady() == true)
    {
        const audio::Status played = mAudio.PlayCollect();
        mReport({played == audio::Status::Ok ? "audio-collect" : "audio-play-error",
                 mGeneration,
                 mStep,
                 0,
                 0,
                 GetTime(),
                 {},
                 0,
                 static_cast<uint32>(played)});
    }
    mHasSaveAcknowledgment = false;
    mProgress = 0;
    ++mRevision;
    mReport({"collected", mGeneration, mStep, 0, mScore, GetTime(), {}, 0, count});
}

void PlaySession::trackDrag(const input::TouchEvent& event, uint64 consumedAt) noexcept
{
    if (event.Phase == input::TouchPhase::Began && mActions.GetOwner(Drag) == event.Id)
    {
        mDragOwner = event.Id;
        mDragBeganAt = consumedAt;
        mTargetEnteredAt = 0;
        mDragPixel = event.PositionPixel;
        mReport({"drag-begin", mGeneration, mStep, event.Id, 0, consumedAt, mDragPixel, mGeometry.Scale});
        ++mRevision;
        return;
    }
    if (mDragOwner != event.Id)
    {
        return;
    }
    const bool isInside = mTarget.Contains(event.PositionPixel);
    if (event.Phase == input::TouchPhase::Moved)
    {
        mDragPixel = event.PositionPixel;
        if (isInside == true && mTargetEnteredAt == 0)
        {
            mTargetEnteredAt = consumedAt;
            mReport({"drag-enter",
                     mGeneration,
                     mStep,
                     event.Id,
                     consumedAt - mDragBeganAt,
                     consumedAt,
                     mDragPixel,
                     mGeometry.Scale});
        }
    }
    else if (event.Phase == input::TouchPhase::Ended)
    {
        mReport({isInside == true ? "drag-drop" : "drag-miss",
                 mGeneration,
                 mStep,
                 event.Id,
                 mTargetEnteredAt == 0 ? 0 : consumedAt - mTargetEnteredAt,
                 consumedAt,
                 event.PositionPixel,
                 mGeometry.Scale});
        mDragOwner = 0;
        if (isInside == true)
        {
            collect(1);
            mAcceptedPixel = event.PositionPixel;
            mCueTime = consumedAt;
        }
    }
    else if (event.Phase == input::TouchPhase::Cancelled)
    {
        mDragOwner = 0;
        mReport({"drag-cancel", mGeneration, mStep, event.Id, 0, consumedAt, event.PositionPixel, mGeometry.Scale});
    }
    ++mRevision;
}

void PlaySession::writeSave() noexcept
{
    if (mCanWrite == false)
    {
        mReport({"save-preserved", mGeneration, mStep, 0, mScore, GetTime()});
        return;
    }
    const filesystem::PublicationResult result = mStorage.SaveScore(mScore);
    mHasSaveAcknowledgment = result.Outcome.Succeeded();
    mHasSaveError = mHasSaveAcknowledgment == false;
    mHasCollected = mHasSaveError;
    mReport({mHasSaveAcknowledgment == true ? "saved" : "save-error",
             mGeneration,
             mStep,
             0,
             mScore,
             GetTime(),
             {},
             0,
             static_cast<uint32>(result.Outcome.Code)});
    ++mRevision;
}

void PlaySession::Advance(uint64 steps) noexcept
{
    if (mPendingPressure != MemoryPressure::None)
    {
        // Discard presentation history before releasing the audio generation.
        // The live scene, caption bindings and unsaved score remain resident.
        mDelayedHead = 0;
        mDelayedCount = 0;
        mDisplayed = {};
        stopAudio();
        mRecovery = mCanPlayAudio == true ? AudioRecovery::OnCollect : AudioRecovery::None;
        mReport({"memory-trim", mGeneration, mStep, 0, static_cast<uint64>(mPendingPressure), GetTime()});
    }
    else if (mRecovery == AudioRecovery::AfterFirstFrame)
    {
        mRecovery = AudioRecovery::NextFrame;
    }
    else if (mRecovery == AudioRecovery::NextFrame)
    {
        startAudio(AudioRecovery::None);
    }
    if (mAudio.IsReady() == true && mAudio.Service() != audio::Status::Ok)
    {
        mReport({"audio-lost", mGeneration, mStep, 0, 0, GetTime()});
        stopAudio();
        mRecovery = mCanPlayAudio == true ? AudioRecovery::OnCollect : AudioRecovery::None;
    }
    // Never reopen a device during the frame that trimmed it, even if
    // the same input batch contains a confirmed collect.
    const uint64 count = mHasLayout == true ? steps : 0;
    for (uint64 index = 0; index < count; ++index)
    {
        consume();
        if (mActions.GetAction(Move).Value != 0)
        {
            mProgress = Min(mProgress + mScene.StepDistance, 1.0F);
        }
    }
    mPendingPressure = MemoryPressure::None;
}

void PlaySession::drawControls() noexcept
{
    for (input::ActionId action = 0; action < Drag; ++action)
    {
        const TouchRectangle bounds = action == Collect ? mCollectVisualBounds : mRegions[action].Bounds;
        uint32 color = mActions.GetOwner(action) != 0 ? CAPTURED_COLOR : INACTIVE_COLOR;
        if (action == Collect && mProgress >= mScene.CollectThreshold)
        {
            color = ACTION_COLOR;
        }
        if (action == Save && (mHasSaveError == true || mHasSaveAcknowledgment == true))
        {
            color = mHasSaveError == true ? ERROR_COLOR : ACCEPTED_COLOR;
        }
        AddRectangle(mFrame, mGeometry, bounds, color);

        const float32 centerXPixel = (bounds.Left + bounds.Right) * 0.5F;
        const float32 centerYPixel = (bounds.Top + bounds.Bottom) * 0.5F;
        const float32 halfPixel =
            Min(bounds.Right - bounds.Left, bounds.Bottom - bounds.Top) * 0.5F * HUD_ICON_FRACTION;
        const float32 innerPixel = halfPixel * 0.5F;
        if (action == Move)
        {
            AddRectangle(mFrame,
                         mGeometry,
                         {centerXPixel - halfPixel,
                          centerYPixel - innerPixel * 0.5F,
                          centerXPixel,
                          centerYPixel + innerPixel * 0.5F},
                         ICON_COLOR);
            constexpr uint32 TRIANGLE_VERTICES = 3;
            presentation::PlayDraw& draw = AddDraw(mFrame, TRIANGLE_VERTICES);
            draw.Constants.Texels.Fill(ICON_COLOR);
            draw.Constants.Vertices = {MakeVertex(mGeometry, centerXPixel, centerYPixel - innerPixel),
                                       MakeVertex(mGeometry, centerXPixel + halfPixel, centerYPixel),
                                       MakeVertex(mGeometry, centerXPixel, centerYPixel + innerPixel)};
        }
        else
        {
            AddRectangle(mFrame,
                         mGeometry,
                         {centerXPixel - halfPixel,
                          centerYPixel - halfPixel,
                          centerXPixel + halfPixel,
                          centerYPixel + halfPixel},
                         ICON_COLOR);
            if (action == Save)
            {
                AddRectangle(
                    mFrame,
                    mGeometry,
                    {centerXPixel - innerPixel, centerYPixel - halfPixel, centerXPixel + innerPixel, centerYPixel},
                    color);
            }
            else
            {
                AddRectangle(mFrame,
                             mGeometry,
                             {centerXPixel - innerPixel,
                              centerYPixel - innerPixel,
                              centerXPixel + innerPixel,
                              centerYPixel + innerPixel},
                             color);
            }
        }
    }
}

void PlaySession::drawRoute() noexcept
{
    const float32 widthPixel = mSafe.Right - mSafe.Left;
    const float32 heightPixel = mSafe.Bottom - mSafe.Top;
    const float32 marginPixel = widthPixel * ROUTE_START;
    const float32 startPixel = mSafe.Left + marginPixel;
    const float32 endPixel = mSafe.Left + widthPixel * ROUTE_END;
    const float32 centerPixel = mSafe.Top + heightPixel * ROUTE_HEIGHT_FRACTION;
    const float32 thicknessPixel = ROUTE_HALF_THICKNESS * mGeometry.Scale;
    AddRectangle(mFrame,
                 mGeometry,
                 {startPixel, centerPixel - thicknessPixel, endPixel, centerPixel + thicknessPixel},
                 TRACK_COLOR);
    const bool isCandidate = mDragOwner != 0 && mTarget.Contains(mDragPixel) == true;
    AddRectangle(mFrame,
                 mGeometry,
                 mTarget,
                 isCandidate == true || mProgress >= mScene.CollectThreshold ? ACTION_COLOR : WAITING_COLOR);
    if (mDragOwner != 0)
    {
        const float32 halfPixel = Min(widthPixel, heightPixel) * DRAG_CUE_FRACTION;
        AddRectangle(
            mFrame,
            mGeometry,
            {mDragPixel.X - halfPixel, mDragPixel.Y - halfPixel, mDragPixel.X + halfPixel, mDragPixel.Y + halfPixel},
            CONTACT_CUE_COLOR);
    }
    presentation::PlayDraw& actor = AddDraw(mFrame, presentation::PLAY_VERTEX_CAPACITY);
    actor.Constants.Texels = mScene.Actor.Texels;
    const float32 actorCenterPixel = startPixel + mProgress * (endPixel - startPixel);
    const float32 pixelsPerUnit = Min(widthPixel, heightPixel) / mScene.CameraHeight;
    for (usize index = 0; index < actor.Constants.Vertices.GetSize(); ++index)
    {
        const presentation::PlayVertex vertex = mScene.Actor.Vertices[index];
        actor.Constants.Vertices[index] = MakeVertex(mGeometry,
                                                     actorCenterPixel + vertex.X * pixelsPerUnit,
                                                     centerPixel + vertex.Y * pixelsPerUnit,
                                                     vertex.U,
                                                     vertex.V);
    }

    const float32 pipWidthPixel = Min(PIP_WIDTH_LOGICAL * mGeometry.Scale, widthPixel * SCORE_PIP_WIDTH_FRACTION);
    const float32 pipGapPixel = Min(PIP_GAP_LOGICAL * mGeometry.Scale, pipWidthPixel * 0.5F);
    for (usize index = 0; index < SCORE_PIP_COUNT; ++index)
    {
        const float32 xPixel = startPixel + (pipWidthPixel + pipGapPixel) * static_cast<float32>(index);
        const float32 yPixel = mSafe.Top + heightPixel * SCORE_TOP_FRACTION;
        AddRectangle(mFrame,
                     mGeometry,
                     {xPixel, yPixel, xPixel + pipWidthPixel, yPixel + pipWidthPixel},
                     index < mScore ? ACCEPTED_COLOR : WAITING_COLOR);
    }
}

void PlaySession::drawContactCues() noexcept
{
    const float32 halfPixel = CONTACT_CUE_HALF_LOGICAL * mGeometry.Scale;
    for (const input::TouchState& contact : mTouches.GetContacts())
    {
        if (contact.IsDown == true || (contact.HasBegun == true && contact.HasEnded == true))
        {
            const TouchPosition position = contact.PositionPixel;
            AddRectangle(
                mFrame,
                mGeometry,
                {position.X - halfPixel, position.Y - halfPixel, position.X + halfPixel, position.Y + halfPixel},
                CONTACT_CUE_COLOR);
        }
    }
    if (mCueTime != 0 &&
        GetTime() - mCueTime < foundation::time::Milliseconds(CONTACT_ACCEPTANCE_MILLISECONDS).Nanoseconds)
    {
        const float32 acceptedHalfPixel = halfPixel * 2;
        AddRectangle(mFrame,
                     mGeometry,
                     {mAcceptedPixel.X - acceptedHalfPixel,
                      mAcceptedPixel.Y - acceptedHalfPixel,
                      mAcceptedPixel.X + acceptedHalfPixel,
                      mAcceptedPixel.Y + acceptedHalfPixel},
                     ACCEPTED_COLOR);
    }
}

const presentation::PlayFrame& PlaySession::BuildFrame() noexcept
{
    mFrame.DrawCount = 0;
    mFrame.Revision = mRevision;
    if (mHasLayout == true)
    {
        drawRoute();
        drawControls();
        if (mStudy.HasContactCues == true)
        {
            drawContactCues();
        }
    }
    mFrameBuiltAt = GetTime();
    if (mStudy.HasDisplayDelay == false || mHasLayout == false)
    {
        return mFrame;
    }

    // Keep normal simulation and frame pacing. Only the image handed to
    // presentation is delayed, with a bounded history and a measured time.
    constexpr uint64 DELAY_NANOSECONDS = foundation::time::Milliseconds(DISPLAY_DELAY_MILLISECONDS).Nanoseconds;
    while (mDelayedCount > 0 && mFrameBuiltAt - mDelayed[mDelayedHead].BuiltAt >= DELAY_NANOSECONDS)
    {
        mDisplayed = mDelayed[mDelayedHead];
        mDelayedHead = (mDelayedHead + 1) % mDelayed.GetSize();
        --mDelayedCount;
    }
    if (mDelayedCount < mDelayed.GetSize())
    {
        mDelayed[(mDelayedHead + mDelayedCount) % mDelayed.GetSize()] = {mFrame, mFrameBuiltAt};
        ++mDelayedCount;
    }
    mFrameBuiltAt = mDisplayed.BuiltAt;
    return mDisplayed.Frame;
}

uint64 PlaySession::GetGeneration() const noexcept
{
    return mGeneration;
}

void PlaySession::ReportSubmission(uint64 revision) noexcept
{
    if (revision > mSubmittedRevision)
    {
        mSubmittedRevision = revision;
        mReport({"submitted", mGeneration, mStep, mFrameBuiltAt, revision, GetTime()});
    }
}
} // namespace ludus::mobile
