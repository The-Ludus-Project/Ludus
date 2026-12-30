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

/// Mac-only pairing UI. The host, camera and widgets all live on the GUI thread.
/// A new epoch invalidates a raster result still in flight at a control transition.
class TrackerControls final : public QWidget
{
public:
    TrackerControls(QWidget& inoutParent, RenderPreview& inoutPreview, foundation::uint64 worldId);
    ~TrackerControls() override;
    void Stop();
    void Refresh(bool isExtraction = false);
    [[nodiscard]] gameplay::camera::CameraSample Sample();
    void Published(const gameplay::camera::CameraSample& shot);
    [[nodiscard]] LUDUS_INLINE bool IsSelected() const noexcept
    {
        return mIsSelected;
    }
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetEpoch() const noexcept
    {
        return mEpoch;
    }

private:
    void pair();
    void revoke();
    void calibrate(bool shouldResume);
    void hold();

    QPointer<RenderPreview> mPreview;
    foundation::uint64 mWorldId;
    foundation::uint64 mEpoch = 0;
    void* mHostOrNull = nullptr;
    LiveCamera mCamera;
    LiveMeasurement mLatest;
    gameplay::camera::CameraSample mPublished;
    QString mAddresses;
    QLabel* mInformation;
    QPushButton* mPair;
    QPushButton* mApprove;
    QPushButton* mCalibrate;
    QPushButton* mResume;
    QPushButton* mRevoke;
    bool mIsSelected = false;
    bool mHasShot = false;
};
} // namespace ludus::editor
