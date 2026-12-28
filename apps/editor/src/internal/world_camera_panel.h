#pragma once

#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/physical_camera.hpp>

#include <QString>
#include <QVector>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
QT_END_NAMESPACE

// Camera tab of the World sidebar. See docs/development/editor-workspace.md#edit-the-worlds-camera.
namespace ludus::editor
{
/// What the World offers the Camera tab.
enum class WorldCameraAvailability : foundation::uint8
{
    /// No imported scene, so the World has no level camera.
    NoScene,
    /// An imported scene without a camera; setting the start view gives it one.
    NoCamera,
    /// A level camera whose settings can be edited.
    Editable,
};

/// Edits the lens, exposure and effect settings of the World's camera and shows the values derived from them.
///
/// The panel never changes the document: each completed edit is requested through SettingsEdited, and the owner shows
/// the accepted settings again with SetCamera or explains a refusal with ShowError. A refused draft stays in its field.
class WorldCameraPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldCameraPanel(QWidget* parentOrNull = nullptr);

    /// Show the World's camera. A changed camera clears the message and any refused draft; the same one keeps them.
    /// @param view Stored start view; read only when Editable. Without physical settings the tab shows the Game
    /// default at the view's field of view, and the first edit stores them.
    void SetCamera(WorldCameraAvailability availability, const PreviewStartView& view);
    /// Width over height at which derived values are shown.
    void SetViewportAspect(foundation::float32 aspect);
    /// Show the result of an accepted edit.
    void ShowStatus(const QString& message);
    /// Show why an edit or a pick was refused, with its repair, until the next accepted edit.
    void ShowError(const QString& message);
    /// Settings the fields currently edit.
    [[nodiscard]] LUDUS_INLINE const gameplay::camera::PhysicalCameraSettings& GetSettings() const noexcept
    {
        return mSettings;
    }

Q_SIGNALS:
    /// A completed edit asks to store settings. They may be invalid; the owner validates them.
    void SettingsEdited(const ludus::gameplay::camera::PhysicalCameraSettings& settings);
    /// Start the viewport gesture that focuses the camera on a clicked surface.
    void FocusPickRequested();
    /// Store the viewport's view as the World's camera.
    void StartViewRequested();

private:
    struct NumberField final
    {
        gameplay::camera::PhysicalCameraSetting Setting = gameplay::camera::PhysicalCameraSetting::None;
        QString Label;
        QLineEdit* EditOrNull = nullptr;
    };

    /// Add one number row to form. Text commits when editing finishes.
    void addNumber(QFormLayout& inoutForm,
                   gameplay::camera::PhysicalCameraSetting setting,
                   const QString& label,
                   const QString& objectName,
                   const QString& toolTip);
    [[nodiscard]] QFormLayout* addGroup(const QString& title);
    void addLensGroups();
    void addExposureGroups();
    void addDerivedGroup();
    void commitNumber(const NumberField& field);
    void applyPreset(foundation::int32 index);
    void applySensorFormat(foundation::int32 index);
    /// Request candidate when it differs from the shown settings.
    void requestEdit(const gameplay::camera::PhysicalCameraSettings& candidate);
    void showSettings();
    void showDerivedValues();
    void updateRows();
    [[nodiscard]] QLineEdit* getEdit(gameplay::camera::PhysicalCameraSetting setting) const;

    gameplay::camera::PhysicalCameraSettings mSettings{};
    foundation::float32 mViewportAspect = gameplay::camera::DEFAULT_CAMERA_VIEWPORT_ASPECT;
    WorldCameraAvailability mAvailability = WorldCameraAvailability::NoScene;
    bool mIsCameraShown = false;
    bool mIsShowing = false;
    QVector<NumberField> mNumbers;
    QWidget* mContent;
    QWidget* mEmpty;
    QLabel* mEmptyText;
    QPushButton* mSetStartView;
    QLabel* mStatus;
    QComboBox* mPreset;
    QComboBox* mMode;
    QComboBox* mSensorFormat;
    QComboBox* mGateFit;
    QCheckBox* mIsFocusedAtInfinity;
    QPushButton* mPickFocus;
    QComboBox* mShutterMode;
    QComboBox* mExposurePolicy;
    QComboBox* mExposurePriority;
    QCheckBox* mHasWhiteBalance;
    QComboBox* mDepthOfField;
    QComboBox* mMotionBlur;
    QLabel* mFieldOfViewOrNull = nullptr;
    QLabel* mFocalLengthOrNull = nullptr;
    QLabel* mApertureDiameterOrNull = nullptr;
    QLabel* mExposureValueOrNull = nullptr;
    QLabel* mShutterOrNull = nullptr;
    QLabel* mHyperfocalOrNull = nullptr;
    QLabel* mFocusRangeOrNull = nullptr;
    /// Rows shown only for one choice, with the form that lays each out.
    QVector<QFormLayout*> mForms;
};
} // namespace ludus::editor
