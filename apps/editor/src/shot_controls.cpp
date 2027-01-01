#include "internal/shot_controls.h"

#include "internal/world_camera.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QButtonGroup>
#include <QCheckBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using camera::PhysicalCameraSetting;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint64;

namespace
{
constexpr float64 MILLISECONDS_PER_SECOND = 1000.0;
/// Longest half-life offered. The delay of a longer one makes a handheld shot hard to aim.
constexpr int32 MAX_STABILIZATION_MILLISECONDS = 200;
/// Three digits, for measuring the readout.
constexpr int32 WIDEST_TRAIL_MILLISECONDS = 888;
constexpr int32 STABILIZATION_STEP_MILLISECONDS = 5;
constexpr int32 STABILIZATION_PAGE_MILLISECONDS = 25;
/// Movement multipliers, from walking the room to crossing a landscape.
constexpr int32 MOTION_SCALES[]{1, 2, 5, 10}; // ludus-style: magic-number the offered choices
/// Height that a fingertip can hold without looking.
constexpr int32 TOUCH_HEIGHT = 44;
constexpr int32 NUMBER_WIDTH = 72;
constexpr int32 FOCAL_LENGTH_SIGNIFICANT_DIGITS = 5;
/// Largest magnitude a field passes on for validation: beyond every setting's range and inside float32.
constexpr float64 LARGEST_ENTRY = 1.0e30;

struct Lock final
{
    const char* Label;
    const char* ToolTip;
    bool camera::ShotLocks::* Member;
};

constexpr Lock LOCKS[]{
    {"Right", "Keep the shot's position along the starting view's right axis.", &camera::ShotLocks::IsRightLocked},
    {"Up", "Keep the shot's height above the starting view.", &camera::ShotLocks::IsUpLocked},
    {"Forward", "Keep the shot's distance along the starting view.", &camera::ShotLocks::IsForwardLocked},
    {"Pan", "Ignore turning left and right.", &camera::ShotLocks::IsPanLocked},
    {"Tilt", "Ignore tilting up and down.", &camera::ShotLocks::IsTiltLocked},
    {"Roll", "Keep the starting horizon.", &camera::ShotLocks::IsRollLocked},
};

float32& GetNumber(camera::PhysicalCameraSettings& inoutSettings, PhysicalCameraSetting setting)
{
    switch (setting)
    {
        case PhysicalCameraSetting::FocalLength:
            return inoutSettings.Lens.FocalLengthMillimetres;
        case PhysicalCameraSetting::FNumber:
            return inoutSettings.Lens.FNumber;
        case PhysicalCameraSetting::FocusDistance:
            return inoutSettings.Lens.FocusDistance;
        case PhysicalCameraSetting::ManualExposureValue100:
            return inoutSettings.Exposure.ManualExposureValue100;
        default:
            LUDUS_UNREACHABLE();
    }
}
} // namespace

ShotControls::ShotControls(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mState = new QLabel(this);
    mState->setObjectName(QStringLiteral("shotState"));
    mState->setWordWrap(true);
    layout->addWidget(mState);
    addMovement();
    addLocks();
    addLens();
    mLensEffects = new QLabel(this);
    mLensEffects->setObjectName(QStringLiteral("shotLensEffects"));
    mLensEffects->setProperty("visualRole", QStringLiteral("secondary"));
    mLensEffects->setWordWrap(true);
    layout->addWidget(mLensEffects);
    mError = new QLabel(this);
    mError->setObjectName(QStringLiteral("shotError"));
    mError->setProperty("visualRole", QStringLiteral("error"));
    mError->setTextFormat(Qt::PlainText);
    mError->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mError->setWordWrap(true);
    // Keep the row, so a message does not shrink the shot above it.
    QSizePolicy policy = mError->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    mError->setSizePolicy(policy);
    mError->hide();
    layout->addWidget(mError);
    showLens();
    showState();
}

void ShotControls::addMovement()
{
    QHBoxLayout* row = new QHBoxLayout();
    static_cast<QVBoxLayout*>(layout())->addLayout(row);
    mClutch = new QPushButton(tr("Hold to clutch"), this);
    mClutch->setObjectName(QStringLiteral("shotClutch"));
    mClutch->setToolTip(tr("Hold, walk back, then release to continue from the same framing. Keyboard: hold C."));
    mClutch->setMinimumHeight(TOUCH_HEIGHT);
    // Shows the hold. Unlike the pressed look, it survives moving the focus to a number field.
    mClutch->setCheckable(true);
    mClutch->setProperty("visualRole", QStringLiteral("toggle"));
    mClutch->setAttribute(Qt::WA_AcceptTouchEvents);
    mClutch->installEventFilter(this);
    row->addWidget(mClutch);
    QPushButton* recenterButton = new QPushButton(tr("Recenter"), this);
    recenterButton->setObjectName(QStringLiteral("shotRecenter"));
    recenterButton->setToolTip(
        tr("Measure axis locks from the current framing. The image does not move. Keyboard: R."));
    recenterButton->setMinimumHeight(TOUCH_HEIGHT);
    connect(recenterButton, &QPushButton::clicked, this, &ShotControls::recenter);
    row->addWidget(recenterButton);
    QPushButton* teleport = new QPushButton(tr("Cut to World view"), this);
    teleport->setObjectName(QStringLiteral("shotTeleport"));
    teleport->setToolTip(tr("Jump to the view in the World viewport and start a new cut. Keyboard: T."));
    teleport->setMinimumHeight(TOUCH_HEIGHT);
    connect(teleport, &QPushButton::clicked, this, &ShotControls::TeleportRequested);
    row->addWidget(teleport);
    row->addStretch(1);

    row->addWidget(new QLabel(tr("Movement"), this));
    QButtonGroup* scales = new QButtonGroup(this);
    for (const int32 scale : MOTION_SCALES)
    {
        QPushButton* button = new QPushButton(tr("%1×").arg(scale), this);
        button->setObjectName(QStringLiteral("shotScale%1").arg(scale));
        button->setToolTip(tr("One step moves the shot %1 times as far. Turning is not scaled.").arg(scale));
        button->setCheckable(true);
        button->setChecked(scale == 1);
        button->setMinimumSize(TOUCH_HEIGHT, TOUCH_HEIGHT);
        button->setProperty("visualRole", QStringLiteral("toggle"));
        scales->addButton(button, scale);
        row->addWidget(button);
    }
    connect(scales, &QButtonGroup::idClicked, this, [this](int32 scale) {
        camera::ShotMotion motion = mShot.GetMotion();
        motion.Scale = static_cast<float64>(scale);
        applyMotion(motion);
    });
}

void ShotControls::addLocks()
{
    QHBoxLayout* row = new QHBoxLayout();
    static_cast<QVBoxLayout*>(layout())->addLayout(row);
    row->addWidget(new QLabel(tr("Lock"), this));
    for (const Lock& lock : LOCKS)
    {
        QCheckBox* box = new QCheckBox(tr(lock.Label), this);
        box->setObjectName(QStringLiteral("shotLock%1").arg(QLatin1String(lock.Label)));
        box->setToolTip(tr(lock.ToolTip));
        row->addWidget(box);
        connect(box, &QCheckBox::toggled, this, [this, &lock](bool isLocked) {
            camera::ShotMotion motion = mShot.GetMotion();
            motion.Locks.*lock.Member = isLocked;
            applyMotion(motion);
        });
    }
    row->addStretch(1);
    row->addWidget(new QLabel(tr("Smoothing"), this));
    mStabilization = new QSlider(Qt::Horizontal, this);
    mStabilization->setObjectName(QStringLiteral("shotStabilization"));
    mStabilization->setAccessibleName(tr("Smoothing"));
    mStabilization->setToolTip(tr("Reduce hand shake. More smoothing makes the shot trail your movement."));
    mStabilization->setRange(0, MAX_STABILIZATION_MILLISECONDS);
    mStabilization->setSingleStep(STABILIZATION_STEP_MILLISECONDS);
    mStabilization->setPageStep(STABILIZATION_PAGE_MILLISECONDS);
    row->addWidget(mStabilization);
    mStabilizationValue = new QLabel(tr("Off"), this);
    mStabilizationValue->setObjectName(QStringLiteral("shotStabilizationValue"));
    // Keep the row still while the value changes.
    mStabilizationValue->setMinimumWidth(
        mStabilizationValue->fontMetrics().horizontalAdvance(tr("Trails %1 ms").arg(WIDEST_TRAIL_MILLISECONDS)));
    row->addWidget(mStabilizationValue);
    connect(mStabilization, &QSlider::valueChanged, this, [this](int32 milliseconds) {
        camera::ShotMotion motion = mShot.GetMotion();
        motion.StabilizationHalfLifeSeconds =
            static_cast<float32>(static_cast<float64>(milliseconds) / MILLISECONDS_PER_SECOND);
        applyMotion(motion);
        const float64 trail = static_cast<float64>(milliseconds) / math::Log(2.0);
        mStabilizationValue->setText(milliseconds == 0 ? tr("Off") : tr("Trails %1 ms").arg(qRound(trail)));
    });
}

QLineEdit* ShotControls::addNumber(const QString& label, const QString& objectName, const QString& toolTip)
{
    QLabel* caption = new QLabel(label, mLens);
    QLineEdit* edit = new QLineEdit(mLens);
    edit->setObjectName(objectName);
    edit->setAccessibleName(label);
    edit->setToolTip(toolTip);
    edit->setMaximumWidth(NUMBER_WIDTH);
    caption->setBuddy(edit);
    mLens->layout()->addWidget(caption);
    mLens->layout()->addWidget(edit);
    return edit;
}

void ShotControls::addLens()
{
    mLens = new QWidget(this);
    QHBoxLayout* row = new QHBoxLayout(mLens);
    row->setContentsMargins(0, 0, 0, 0);
    static_cast<QVBoxLayout*>(layout())->addWidget(mLens);
    mFocalLength = addNumber(tr("Focal length (mm)"),
                             QStringLiteral("shotFocalLength"),
                             tr("Longer magnifies the subject and narrows the view."));
    mFNumber = addNumber(tr("Aperture f/"),
                         QStringLiteral("shotFNumber"),
                         tr("Lower blurs more in front of and behind the focus."));
    mFocus = addNumber(tr("Focus (m)"), QStringLiteral("shotFocus"), tr("Distance from the lens to the sharp plane."));
    mExposure = addNumber(tr("Exposure (EV100)"),
                          QStringLiteral("shotExposure"),
                          tr("Higher suits a brighter scene. Leave empty to meter automatically."));
    mExposure->setPlaceholderText(tr("Auto"));
    row->addStretch(1);
    connect(mFocalLength, &QLineEdit::editingFinished, this, [this]() {
        commitLens(*mFocalLength, PhysicalCameraSetting::FocalLength);
    });
    connect(mFNumber, &QLineEdit::editingFinished, this, [this]() {
        commitLens(*mFNumber, PhysicalCameraSetting::FNumber);
    });
    connect(mFocus, &QLineEdit::editingFinished, this, [this]() {
        commitLens(*mFocus, PhysicalCameraSetting::FocusDistance);
    });
    connect(mExposure, &QLineEdit::editingFinished, this, [this]() {
        commitLens(*mExposure, PhysicalCameraSetting::ManualExposureValue100);
    });
}

bool ShotControls::Start(const camera::CameraSample& tracked, uint64 timeUs, float32 viewportAspect)
{
    if (mShot.Start(tracked, timeUs) != camera::CameraStatus::Success)
    {
        return false;
    }
    mIsHoldingClutch = false;
    mViewportAspect = viewportAspect;
    const bool isPerspective = tracked.Lens.Projection != camera::CameraProjection::OrthographicFinite;
    mLens->setEnabled(isPerspective);
    mSettings = {};
    if (isPerspective == true)
    {
        // Name the view's own field of view as a focal length, so starting does not change the framing.
        mSettings.Lens.VerticalFov = tracked.Lens.VerticalFov;
        mSettings.Effects.DepthOfField = camera::CameraEffectPolicy::Physical;
        camera::PhysicalCameraDiagnostic diagnostic;
        const bool hasLens = camera::TrySetFieldOfViewAuthority(mSettings,
                                                                mViewportAspect,
                                                                camera::CameraFieldOfViewAuthority::FocalLength,
                                                                mSettings) == camera::CameraStatus::Success &&
                             mShot.SetLens(mSettings, mViewportAspect, diagnostic) == camera::CameraStatus::Success;
        mLens->setEnabled(hasLens);
    }
    showError({});
    showLens();
    showState();
    return true;
}

camera::CameraSample ShotControls::Evaluate(const camera::CameraSample& tracked, uint64 timeUs)
{
    camera::CameraSample shot = mShot.GetShot();
    const camera::CameraStatus status = mShot.Evaluate(tracked, { .TimeUs = timeUs }, shot);
    if (status != camera::CameraStatus::Success && status != camera::CameraStatus::NoValidPose)
    {
        showError(tr("The shot cannot follow this movement. Choose a lower movement scale, or hold and release the "
                     "clutch to continue from this framing."));
        mHasMotionError = true;
    }
    else if (mHasMotionError == true)
    {
        showError({});
    }
    return shot;
}

void ShotControls::LoseTracking()
{
    if (mShot.IsLost() == false)
    {
        mShot.LoseTracking();
        showState();
    }
}

void ShotControls::Resume()
{
    static_cast<void>(mShot.Resume());
    if (mIsHoldingClutch == false)
    {
        static_cast<void>(mShot.ReleaseClutch());
    }
    showState();
}

void ShotControls::Teleport(const camera::CameraPose& poseWorld)
{
    if (mShot.Teleport(poseWorld) != camera::CameraStatus::Success)
    {
        showError(tr("The World view has no usable position. Press F in the World view to frame an object, then cut "
                     "again."));
        return;
    }
    showError({});
    showState();
    Q_EMIT StartingViewChanged();
}

void ShotControls::setHoldingClutch(bool isHolding)
{
    mIsHoldingClutch = isHolding;
    if (isHolding == true)
    {
        mShot.HoldClutch();
    }
    else
    {
        // A release without tracking stays held; Resume finishes it.
        static_cast<void>(mShot.ReleaseClutch());
    }
    showState();
}

void ShotControls::changeEvent(QEvent* eventOrNull)
{
    QWidget::changeEvent(eventOrNull);
    // Another window receives the key release, so the hold would never end.
    if (eventOrNull->type() == QEvent::ActivationChange && isActiveWindow() == false && mIsHoldingClutch == true)
    {
        setHoldingClutch(false);
    }
}

void ShotControls::recenter()
{
    if (mShot.Recenter() == camera::CameraStatus::Success)
    {
        Q_EMIT StartingViewChanged();
    }
}

void ShotControls::applyMotion(const camera::ShotMotion& motion)
{
    const camera::CameraStatus status = mShot.SetMotion(motion);
    LUDUS_ASSERT(status == camera::CameraStatus::Success);
    static_cast<void>(status);
    showError({});
}

void ShotControls::commitLens(QLineEdit& inoutEdit, PhysicalCameraSetting setting)
{
    if (inoutEdit.isModified() == false)
    {
        return;
    }
    const QString text = inoutEdit.text().trimmed();
    camera::PhysicalCameraSettings candidate = mSettings;
    const bool isExposure = setting == PhysicalCameraSetting::ManualExposureValue100;
    if (isExposure == true && text.isEmpty() == true)
    {
        candidate.Exposure.Policy = camera::CameraExposurePolicy::Metered;
        candidate.Exposure.ManualExposureValue100 = 0;
    }
    else
    {
        float64 value = 0;
        if (TryParseCameraNumber(text, value) == false)
        {
            showError(tr("%1: \"%2\" is not a number. Enter a decimal such as %3.")
                          .arg(inoutEdit.accessibleName(), text, FormatCameraDecimal(GetNumber(mSettings, setting))));
            return;
        }
        GetNumber(candidate, setting) = static_cast<float32>(math::Clamp(value, -LARGEST_ENTRY, LARGEST_ENTRY));
        if (isExposure == true)
        {
            candidate.Exposure.Policy = camera::CameraExposurePolicy::Manual;
        }
        if (setting == PhysicalCameraSetting::FocusDistance)
        {
            candidate.Lens.IsFocusedAtInfinity = false;
        }
    }
    QString error;
    camera::PhysicalCameraDiagnostic diagnostic;
    if (CheckPhysicalCamera(candidate, error) == false ||
        mShot.SetLens(candidate, mViewportAspect, diagnostic) != camera::CameraStatus::Success)
    {
        // The refused text stays in its field. Name that field as the panel does, then the accepted range.
        const QString reason = error.isEmpty() == true ? tr("this lens cannot be drawn")
                                                       : error.mid(error.indexOf(QLatin1Char(':')) + 1).trimmed();
        showError(tr("%1: %2. The shot keeps its last lens.").arg(inoutEdit.accessibleName(), reason));
        return;
    }
    mSettings = candidate;
    showError({});
    showLens();
}

void ShotControls::showLens()
{
    for (QLineEdit* edit : {mFocalLength, mFNumber, mFocus, mExposure})
    {
        edit->clear();
    }
    camera::PhysicalCameraResolution resolution;
    camera::PhysicalCameraDiagnostic diagnostic;
    if (mLens->isEnabled() == false || camera::TryResolvePhysicalCamera(mSettings,
                                                                        mShot.GetShot().Lens,
                                                                        { .ViewportAspect = mViewportAspect },
                                                                        resolution,
                                                                        diagnostic) != camera::CameraStatus::Success)
    {
        mLensEffects->setText(
            tr("Lens controls need a perspective view. Switch the World view to Perspective, then restart."));
        return;
    }
    // A focal length derived from a field of view has digits nobody reads. An unedited field is never read back.
    mFocalLength->setText(QString::number(static_cast<float64>(mSettings.Lens.FocalLengthMillimetres),
                                          'g',
                                          FOCAL_LENGTH_SIGNIFICANT_DIGITS));
    mFNumber->setText(FormatCameraDecimal(mSettings.Lens.FNumber));
    mFocus->setText(mSettings.Lens.IsFocusedAtInfinity == true ? QString()
                                                               : FormatCameraDecimal(mSettings.Lens.FocusDistance));
    if (mSettings.Exposure.Policy == camera::CameraExposurePolicy::Manual)
    {
        mExposure->setText(FormatCameraDecimal(mSettings.Exposure.ManualExposureValue100));
    }
    const camera::PhysicalCameraReadout& readout = resolution.Readout;
    const QString nearLimit = QString::number(static_cast<float64>(readout.NearFocusLimit), 'f', 2);
    const QString range =
        readout.IsFarFocusLimitInfinite == true
            ? tr("Sharp from %1 m to the horizon.").arg(nearLimit)
            : tr("Sharp from %1 m to %2 m.")
                  .arg(nearLimit, QString::number(static_cast<float64>(readout.FarFocusLimit), 'f', 2));
    mLensEffects->setText(tr("%1 This preview draws focal length only. Blur, exposure and motion blur are kept with "
                             "the shot but not shown.")
                              .arg(range));
}

void ShotControls::showState()
{
    const bool isClutched = mShot.IsClutched();
    mClutch->setChecked(isClutched);
    mClutch->setText(isClutched == true ? tr("Clutch held") : tr("Hold to clutch"));
    if (mShot.IsLost() == true)
    {
        mState->setText(isClutched == true ? tr("Tracking lost · The clutch stays held until tracking resumes.")
                                           : tr("Tracking lost · The framing is held until tracking resumes."));
    }
    else
    {
        mState->setText(isClutched == true ? tr("Framing held · Walk back, then release the clutch to continue.")
                                           : tr("Following · The shot moves with the tracker."));
    }
}

void ShotControls::showError(const QString& message)
{
    mHasMotionError = false;
    if (mError->text() != message)
    {
        mError->setText(message);
        mError->setVisible(message.isEmpty() == false);
    }
}

bool ShotControls::HandleKey(const QKeyEvent& event)
{
    const bool isPress = event.type() == QEvent::KeyPress;
    if (event.modifiers() != Qt::NoModifier && isPress == true)
    {
        return false;
    }
    switch (event.key())
    {
        case Qt::Key_C:
            if (event.isAutoRepeat() == false)
            {
                setHoldingClutch(isPress);
            }
            return true;
        case Qt::Key_R:
            if (isPress == true && event.isAutoRepeat() == false)
            {
                recenter();
            }
            return true;
        case Qt::Key_T:
            if (isPress == true && event.isAutoRepeat() == false)
            {
                Q_EMIT TeleportRequested();
            }
            return true;
        default:
            return false;
    }
}

bool ShotControls::eventFilter(QObject* watchedOrNull, QEvent* eventOrNull)
{
    LUDUS_ASSERT(watchedOrNull == mClutch && eventOrNull != nullptr);
    // A plain button releases when a finger drifts off it, which would move the shot mid-walk. Here only lifting does.
    switch (eventOrNull->type())
    {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
            if (static_cast<QMouseEvent*>(eventOrNull)->button() == Qt::LeftButton)
            {
                mClutch->setFocus(Qt::MouseFocusReason);
                setHoldingClutch(true);
            }
            return true;
        case QEvent::MouseButtonRelease:
            if (static_cast<QMouseEvent*>(eventOrNull)->button() == Qt::LeftButton)
            {
                setHoldingClutch(false);
            }
            return true;
        case QEvent::MouseMove:
        case QEvent::TouchUpdate:
            return true;
        case QEvent::TouchBegin:
            setHoldingClutch(true);
            return true;
        case QEvent::TouchEnd:
        case QEvent::TouchCancel:
            setHoldingClutch(false);
            return true;
        case QEvent::KeyPress:
        case QEvent::KeyRelease: {
            const QKeyEvent* key = static_cast<QKeyEvent*>(eventOrNull);
            if (key->key() != Qt::Key_Space)
            {
                return false;
            }
            if (key->isAutoRepeat() == false)
            {
                setHoldingClutch(eventOrNull->type() == QEvent::KeyPress);
            }
            return true;
        }
        default:
            return QWidget::eventFilter(watchedOrNull, eventOrNull);
    }
}
} // namespace ludus::editor
