#pragma once

#include "internal/camera_take_recorder.h"
#include "internal/live_camera.h"

#include <ludus/foundation/base/core.h>

#include <QPointer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace ludus::editor
{
class RenderPreview;

/// Mac-only pairing UI. The GUI reads snapshots from the serial network queue.
/// A new epoch invalidates a raster result still in flight at a control transition.
class TrackerControls final : public QWidget
{
    Q_OBJECT
public:
    TrackerControls(QWidget& inoutParent, RenderPreview& inoutPreview, foundation::uint64 worldId);
    ~TrackerControls() override;
    void Stop();
    [[nodiscard]] LUDUS_INLINE bool IsTracking() const noexcept
    {
        return mCamera.IsTracking();
    }
    void Refresh(bool isExtraction = false);
    [[nodiscard]] gameplay::camera::CameraSample Sample();
    void Published(const gameplay::camera::CameraSample& shot);
    [[nodiscard]] LUDUS_INLINE bool IsSelected() const noexcept
    {
        return mIsSelected;
    }
    [[nodiscard]] LUDUS_INLINE bool IsShowingCode() const noexcept
    {
        return mPort != 0;
    }
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetEpoch() const noexcept
    {
        return mEpoch;
    }

Q_SIGNALS:
    void PoseReady();

private:
    void armNotification();
    void pair();
    void reserveOffsetSpace(bool shouldReserve);
    void revoke();
    void clearOffer();
    void showOffer();
    void calibrate(bool shouldResume);
    void hold();
    void beginCheck(bool shouldMeasure);
    void toggleRecording();
    /// Stop recording and offer to save the take. A cancelled or failed save keeps the take for another attempt.
    void finishRecording();
    void addRecordingMark();
    void refreshRecording();
    void showGuidance(const QString& message, const QString& prompt, bool canSetMark);

    QPointer<RenderPreview> mPreview;
    foundation::uint64 mWorldId;
    foundation::uint64 mEpoch = 0;
    void* mHostOrNull = nullptr;
    LiveCamera mCamera;
    CameraTakeRecorder mRecorder;
    LiveMeasurement mLatest;
    gameplay::camera::CameraSample mPublished;
    QString mOffer;
    foundation::uint16 mPort = 0;
    QWidget* mPairing;
    QLabel* mRecipient;
    QLabel* mCode;
    QLabel* mCountdown;
    QPushButton* mCopy;
    QLabel* mInstruction;
    QLabel* mOffset;
    QLabel* mInformation;
    QPushButton* mMovement;
    QPushButton* mTravel;
    QPushButton* mSetMark;
    QPushButton* mEndCheck;
    QPushButton* mDetails;
    QPushButton* mRecord;
    QPushButton* mRecordMark;
    QLabel* mRecording;
    QString mRecordingProblem;
    QString mCalibrationFailure;
    QPushButton* mPair;
    QPushButton* mApprove;
    QPushButton* mCalibrate;
    QPushButton* mResume;
    QPushButton* mRevoke;
    bool mIsSelected = false;
    bool mHasShot = false;
    bool mHasUnsavedTake = false;
};
} // namespace ludus::editor
