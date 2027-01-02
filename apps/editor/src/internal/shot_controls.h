#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/gameplay/camera/tracked_shot.hpp>

#include <QWidget>

QT_BEGIN_NAMESPACE
class QKeyEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Operator controls of one tracked shot, for mouse, touch and keyboard. Owns the shot; the host supplies tracked
/// poses, draws the returned view and never reads the controls. A refused edit explains its repair here and keeps the
/// last accepted value. See docs/architecture/virtual-camera.md#operate-the-shot.
class ShotControls final : public QWidget
{
    Q_OBJECT

public:
    explicit ShotControls(QWidget* parentOrNull = nullptr);

    /// Begin at a tracked view. Keeps the movement settings and takes the lens from the view.
    /// @param viewportAspect Width over height of the drawn shot.
    /// @return False for an invalid view; the previous shot is then intact.
    [[nodiscard]] bool
    Start(const gameplay::camera::CameraSample& tracked, foundation::uint64 timeUs, foundation::float32 viewportAspect);
    /// Shot to draw for a tracked pose at a nondecreasing time. Shows a refused move and returns the held shot.
    [[nodiscard]] gameplay::camera::CameraSample Evaluate(const gameplay::camera::CameraSample& tracked,
                                                          foundation::uint64 timeUs);
    /// Hold the framing until Resume.
    void LoseTracking();
    /// Continue from the held framing. Also finishes a clutch release that the loss refused.
    void Resume();
    /// Cut to a World pose.
    void Teleport(const gameplay::camera::CameraPose& poseWorld);

    /// Clutch while C is held, recenter with R and cut with T. Call from the window for keys no field consumed.
    /// @return Whether the key was used.
    [[nodiscard]] bool HandleKey(const QKeyEvent& event);

    /// Shot state, for the host's drawing and for tests.
    [[nodiscard]] LUDUS_INLINE const gameplay::camera::TrackedShot& GetShot() const noexcept
    {
        return mShot;
    }

Q_SIGNALS:
    /// The operator asks to cut to the host's World view. The host answers with Teleport.
    void TeleportRequested();
    /// Recenter or Teleport made the current framing the starting view.
    void StartingViewChanged();

protected:
    bool eventFilter(QObject* watchedOrNull, QEvent* eventOrNull) override;
    void changeEvent(QEvent* eventOrNull) override;

private:
    void addMovement();
    void addLocks();
    void addLens();
    [[nodiscard]] QLineEdit* addNumber(const QString& label, const QString& objectName, const QString& toolTip);
    void setHoldingClutch(bool isHolding);
    void recenter();
    void applyMotion(const gameplay::camera::ShotMotion& motion);
    void commitLens(QLineEdit& inoutEdit, gameplay::camera::PhysicalCameraSetting setting);
    void showLens();
    void showState();
    void showError(const QString& message);

    gameplay::camera::TrackedShot mShot;
    gameplay::camera::PhysicalCameraSettings mSettings{};
    foundation::float32 mViewportAspect = gameplay::camera::DEFAULT_CAMERA_VIEWPORT_ASPECT;
    bool mIsHoldingClutch = false;
    bool mHasMotionError = false;
    QWidget* mLens;
    QPushButton* mClutch;
    QSlider* mStabilization;
    QLabel* mStabilizationValue;
    QLineEdit* mFocalLength;
    QLineEdit* mFNumber;
    QLineEdit* mFocus;
    QLineEdit* mExposure;
    QLabel* mLensEffects;
    QLabel* mState;
    QLabel* mError;
};
} // namespace ludus::editor
