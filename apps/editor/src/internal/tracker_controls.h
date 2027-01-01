#pragma once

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
    /// Measure the displacement readout from a new starting view.
    void ResetOffset(const gameplay::camera::CameraPose& poseWorld) noexcept;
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
    /// The next tracked sample starts at the World view, or continues from the held shot when isResumed is true.
    void Calibrated(bool isResumed);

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
    void showGuidance(const QString& message, const QString& prompt, bool canSetMark);

    QPointer<RenderPreview> mPreview;
    foundation::uint64 mWorldId;
    foundation::uint64 mEpoch = 0;
    void* mHostOrNull = nullptr;
    LiveCamera mCamera;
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
    QString mCalibrationFailure;
    QPushButton* mPair;
    QPushButton* mApprove;
    QPushButton* mCalibrate;
    QPushButton* mResume;
    QPushButton* mRevoke;
    bool mIsSelected = false;
    bool mHasShot = false;
};
} // namespace ludus::editor
