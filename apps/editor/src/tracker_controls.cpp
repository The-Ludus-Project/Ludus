#include "internal/tracker_controls.h"

#include "internal/render_preview.h"

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/tracking.hpp>

#include <QCheckBox>
#include <QClipboard>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QSizePolicy>
#include <QVBoxLayout>

namespace ludus::editor
{
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::isize;
using foundation::uint16;
using foundation::uint64;

namespace
{
struct Snapshot final
{
    QString Message;
    QString Prompt;
    bool CanSetMark = false;
    LiveMeasurement Latest;
    uint64 Discarded = 0;
    uint64 SecondsRemaining = 0;
    uint16 Port = 0;
    bool CanApprove = false;
    bool HasEnded = false;
};

// Bridge.swift invokes both callbacks synchronously. No pointer escapes the read.
void ReadStatus(void* context,
                const char* text,
                uint16 port,
                bool canApprove,
                bool hasEnded,
                uint64 holds,
                uint64 discarded,
                uint64 secondsRemaining,
                const char* prompt,
                bool canSetMark)
{
    LUDUS_ASSERT(context != nullptr && text != nullptr && prompt != nullptr);
    Snapshot& snapshot = *static_cast<Snapshot*>(context);
    snapshot.Message = QString::fromUtf8(text);
    snapshot.Prompt = QString::fromUtf8(prompt);
    snapshot.CanSetMark = canSetMark;
    snapshot.Port = port;
    snapshot.CanApprove = canApprove;
    snapshot.HasEnded = hasEnded;
    snapshot.Latest.Holds = holds;
    snapshot.Discarded = discarded;
    snapshot.SecondsRemaining = secondsRemaining;
}

void ReadPose(void* context,
              uint64 nowUs,
              uint64 generation,
              uint64 origin,
              uint64 sequence,
              uint64 captureUs,
              uint64 uncertaintyUs,
              float32 x,
              float32 y,
              float32 z,
              float32 qx,
              float32 qy,
              float32 qz,
              float32 qw)
{
    LUDUS_ASSERT(context != nullptr);
    LiveMeasurement& latest = static_cast<Snapshot*>(context)->Latest;
    latest.NowUs = nowUs;
    latest.UncertaintyUs = uncertaintyUs;
    latest.Sample =
    {
        .Stream = { .Generation = generation, .Origin = origin },
        .Sequence = sequence,
        .CaptureUs = captureUs,
        .DeviceToTracking =
        {
            .Position = {static_cast<float64>(x), static_cast<float64>(y), static_cast<float64>(z)},
            .Orientation = {qx, qy, qz, qw},
        },
    };
}

struct PairingCode final
{
    QString Text;
    QPixmap Image;
};

void ReadOffer(void* context, const char* text, const void* bytesOrNull, int32 size)
{
    LUDUS_ASSERT(context != nullptr && text != nullptr);
    PairingCode& code = *static_cast<PairingCode*>(context);
    code.Text = QString::fromUtf8(text);
    // Scale whole modules with nearest-neighbour sampling, including the white margin.
    constexpr int32 MODULE_PIXELS = 6;
    if (bytesOrNull != nullptr && size > 0 &&
        code.Image.loadFromData(static_cast<const uchar*>(bytesOrNull), static_cast<uint>(size), "PNG") == true)
    {
        code.Image = code.Image.scaled(code.Image.size() * MODULE_PIXELS, Qt::KeepAspectRatio, Qt::FastTransformation);
    }
}

extern "C" void LudusMakePoseOffer(const char* payload, void* context, decltype(&ReadOffer) receive);
extern "C" void* LudusOpenPoseHost(uint64 maximumAgeUs);
extern "C" void LudusArmPoseHost(void* handle, void* context, void (*wake)(void*));
extern "C" void LudusClosePoseHost(void* handle);
extern "C" void LudusApprovePoseHost(void* handle);
extern "C" void LudusMarkPoseHost(void* handle);
extern "C" void LudusPublishPoseHost(void* handle);
extern "C" void LudusBeginPoseCheck(void* handle, bool shouldMeasure);
extern "C" void LudusSetPoseMark(void* handle);
extern "C" void LudusEndPoseCheck(void* handle);
extern "C" void LudusAllowPoseView(void* handle, bool isAllowed);
extern "C" bool LudusHasPoseViewer(void* handle);
// Copies bounded BGRA rows before it returns.
extern "C" void LudusShowPoseView(void* handle,
                                  const void* pixels,
                                  isize stride,
                                  int32 width,
                                  int32 height,
                                  uint64 revision,
                                  bool isTracking);

struct ViewReport final
{
    QString Label;
    QString Notice;
    QString Detail;
};

void ReadView(void* context, const char* label, const char* notice, const char* detail)
{
    LUDUS_ASSERT(context != nullptr && label != nullptr && notice != nullptr && detail != nullptr);
    ViewReport& report = *static_cast<ViewReport*>(context);
    report.Label = QString::fromUtf8(label);
    report.Notice = QString::fromUtf8(notice);
    report.Detail = QString::fromUtf8(detail);
}

extern "C" void LudusReadPoseView(void* handle, void* context, decltype(&ReadView) receive);
extern "C" void LudusReadPoseHost(void* handle,
                                  void* context,
                                  bool isExtraction,
                                  decltype(&ReadStatus) status,
                                  decltype(&ReadPose) pose);
} // namespace

TrackerControls::TrackerControls(QWidget& inoutParent, RenderPreview& inoutPreview, uint64 worldId)
    : QWidget(&inoutParent), mPreview(&inoutPreview), mWorldId(worldId)
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mPairing = new QWidget(this);
    QHBoxLayout* pairing = new QHBoxLayout(mPairing);
    pairing->setContentsMargins(0, 0, 0, 0);
    mCode = new QLabel(mPairing);
    mCode->setObjectName(QStringLiteral("trackerCode"));
    pairing->addWidget(mCode);
    QVBoxLayout* instructions = new QVBoxLayout();
    pairing->addLayout(instructions, 1);
    QLabel* heading = new QLabel(tr("1 of 4 · Connect your iPad"), mPairing);
    QFont headingFont = heading->font();
    headingFont.setBold(true);
    heading->setFont(headingFont);
    instructions->addWidget(heading);
    QLabel* help = new QLabel(tr("Open Ludus Tracker and tap Scan Mac code. Keep Wi-Fi and Bluetooth on."), mPairing);
    help->setWordWrap(true);
    instructions->addWidget(help);
    mRecipient = new QLabel(mPairing);
    instructions->addWidget(mRecipient);
    mCountdown = new QLabel(mPairing);
    instructions->addWidget(mCountdown);
    mCopy = new QPushButton(tr("Copy code"), mPairing);
    mCopy->setToolTip(tr("Copy the one-use code to paste in Ludus Tracker. Keep it private."));
    instructions->addWidget(mCopy, 0, Qt::AlignLeft);
    connect(mCopy, &QPushButton::clicked, this, [this]() {
        if (mOffer.isEmpty() == false)
        {
            QGuiApplication::clipboard()->setText(mOffer);
            mCopy->setText(tr("Copied · Tap Paste on iPad"));
        }
    });
    layout->addWidget(mPairing);
    mInstruction = new QLabel(this);
    mInstruction->setObjectName(QStringLiteral("trackerInstruction"));
    mInstruction->setFont(headingFont);
    mInstruction->setTextFormat(Qt::PlainText);
    mInstruction->setWordWrap(true);
    // Leave room for the wrapped recovery prompt. A one-line Live message
    // must not zoom the displayed shot when tracking resumes.
    mInstruction->setMinimumHeight(mInstruction->fontMetrics().height() + mInstruction->fontMetrics().lineSpacing());
    layout->addWidget(mInstruction);
    mOffset = new QLabel(this);
    mOffset->setObjectName(QStringLiteral("trackerShotOffset"));
    mOffset->setTextFormat(Qt::PlainText);
    mOffset->setWordWrap(true);
    layout->addWidget(mOffset);
    mInformation = new QLabel(this);
    mInformation->setObjectName(QStringLiteral("trackerInformation"));
    mInformation->setWordWrap(true);
    mInformation->setTextFormat(Qt::PlainText);
    mInformation->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mInformation);
    QHBoxLayout* buttons = new QHBoxLayout();
    layout->addLayout(buttons);
    mPair = new QPushButton(tr("Pair iPad"), this);
    mApprove = new QPushButton(tr("Approve"), this);
    mCalibrate = new QPushButton(tr("Calibrate from current view"), this);
    mResume = new QPushButton(tr("Resume here"), this);
    mRevoke = new QPushButton(tr("Revoke"), this);
    mPair->setObjectName(QStringLiteral("trackerPair"));
    buttons->addWidget(mPair);
    mApprove->setObjectName(QStringLiteral("trackerApprove"));
    buttons->addWidget(mApprove);
    mCalibrate->setObjectName(QStringLiteral("trackerCalibrate"));
    buttons->addWidget(mCalibrate);
    mResume->setObjectName(QStringLiteral("trackerResume"));
    buttons->addWidget(mResume);
    mRevoke->setObjectName(QStringLiteral("trackerRevoke"));
    mMovement = new QPushButton(tr("Check motion"), this);
    mMovement->setObjectName(QStringLiteral("trackerMovement"));
    mTravel = new QPushButton(tr("Measure travel"), this);
    mTravel->setObjectName(QStringLiteral("trackerTravel"));
    mSetMark = new QPushButton(tr("Set mark A"), this);
    mSetMark->setObjectName(QStringLiteral("trackerSetMark"));
    mEndCheck = new QPushButton(tr("End check"), this);
    mEndCheck->setObjectName(QStringLiteral("trackerEndCheck"));
    mDetails = new QPushButton(tr("Details"), this);
    mDetails->setObjectName(QStringLiteral("trackerDetails"));
    mDetails->setCheckable(true);
    buttons->addWidget(mMovement);
    buttons->addWidget(mTravel);
    buttons->addWidget(mSetMark);
    buttons->addWidget(mEndCheck);
    buttons->addWidget(mDetails);
    buttons->addWidget(mRevoke);
    mView = new QCheckBox(tr("Show on iPad"), this);
    mView->setObjectName(QStringLiteral("trackerView"));
    mView->setChecked(true);
    mView->setToolTip(tr("Send this camera's picture to the paired iPad. Tracking continues when it is off."));
    mViewNotice = new QLabel(this);
    mViewNotice->setObjectName(QStringLiteral("trackerViewNotice"));
    mViewNotice->setTextFormat(Qt::PlainText);
    mViewNotice->setWordWrap(true);
    QHBoxLayout* viewRow = new QHBoxLayout();
    viewRow->addWidget(mView);
    viewRow->addWidget(mViewNotice, 1);
    layout->addLayout(viewRow);
    connect(mView, &QCheckBox::toggled, this, [this](bool isChecked) {
        if (mHostOrNull != nullptr)
        {
            LudusAllowPoseView(mHostOrNull, isChecked);
            Refresh();
        }
    });
    connect(mMovement, &QPushButton::clicked, this, [this]() { beginCheck(false); });
    connect(mTravel, &QPushButton::clicked, this, [this]() { beginCheck(true); });
    connect(mSetMark, &QPushButton::clicked, this, [this]() {
        Refresh();
        if (mHostOrNull != nullptr && mCamera.IsTracking() == true)
        {
            LudusSetPoseMark(mHostOrNull);
            Refresh();
        }
    });
    connect(mEndCheck, &QPushButton::clicked, this, [this]() {
        if (mHostOrNull != nullptr)
        {
            LudusEndPoseCheck(mHostOrNull);
            Refresh();
        }
    });
    connect(mDetails, &QPushButton::clicked, this, [this]() { Refresh(); });
    connect(this, &TrackerControls::PoseReady, this, &TrackerControls::armNotification);
    connect(mPair, &QPushButton::clicked, this, &TrackerControls::pair);
    connect(mApprove, &QPushButton::clicked, this, [this]() {
        if (mHostOrNull != nullptr)
        {
            LudusApprovePoseHost(mHostOrNull);
            Refresh();
        }
    });
    connect(mCalibrate, &QPushButton::clicked, this, [this]() { calibrate(false); });
    connect(mResume, &QPushButton::clicked, this, [this]() { calibrate(true); });
    connect(mRevoke, &QPushButton::clicked, this, &TrackerControls::revoke);
    Stop();
}

TrackerControls::~TrackerControls()
{
    revoke();
}

void TrackerControls::armNotification()
{
    if (mHostOrNull != nullptr && mCamera.IsTracking() == true)
    {
        // Never touch the widget on the network queue. Qt discards queued
        // calls on destruction. revoke() synchronously retires the callback.
        LudusArmPoseHost(mHostOrNull, this, [](void* context) {
            LUDUS_ASSERT(context != nullptr);
            QMetaObject::invokeMethod(static_cast<TrackerControls*>(context),
                                      &TrackerControls::PoseReady,
                                      Qt::QueuedConnection);
        });
    }
}

void TrackerControls::hold()
{
    if (mCamera.IsTracking() == true)
    {
        mCamera.Hold();
        ++mEpoch;
    }
}

void TrackerControls::clearOffer()
{
    mPairing->hide();
    mInformation->hide();
    mRevoke->setText(tr("Revoke"));
    mCode->clear();
    mRecipient->clear();
    mOffer.clear();
    mPort = 0;
}

void TrackerControls::showOffer()
{
    PairingCode code;
    LudusMakePoseOffer(mOffer.toUtf8().constData(), &code, ReadOffer);
    mRecipient->setText(tr("%1 · Session Camera").arg(code.Text));
    mCopy->setText(tr("Copy code"));
    mCopy->setEnabled(mOffer.isEmpty() == false);
    if (code.Image.isNull() == true)
    {
        mCode->setText(tr("Use Copy code."));
    }
    else
    {
        mCode->setPixmap(code.Image);
    }
}

void TrackerControls::revoke()
{
    clearOffer();
    hold();
    if (mHostOrNull != nullptr)
    {
        LudusClosePoseHost(mHostOrNull);
        mHostOrNull = nullptr;
    }
    mLatest = {};
    mCalibrationFailure.clear();
    mInstruction->show();
    mInstruction->setText(tr("Sharing revoked. Pair iPad again to resume."));
    mInformation->clear();
    mOffset->hide();
    mMovement->hide();
    mTravel->hide();
    mSetMark->hide();
    mEndCheck->hide();
    mDetails->setChecked(false);
    mDetails->hide();
    mView->hide();
    mViewNotice->clear();
    mPair->show();
    mRevoke->hide();
    mApprove->hide();
    mCalibrate->hide();
    mResume->hide();
}

void TrackerControls::Stop()
{
    revoke();
    mInstruction->hide();
    mHasShot = false;
    mIsSelected = false;
    reserveOffsetSpace(false);
    ++mEpoch;
}

void TrackerControls::reserveOffsetSpace(bool shouldReserve)
{
    // Hide old measurements on disconnect and rebase without enlarging
    // the image for the frames before a new offset is published.
    QSizePolicy policy = mOffset->sizePolicy();
    policy.setRetainSizeWhenHidden(shouldReserve);
    mOffset->setSizePolicy(policy);
}

void TrackerControls::pair()
{
    if (mPreview.isNull() == true || mHostOrNull != nullptr)
    {
        return;
    }
    if (mIsSelected == false)
    {
        mPublished = mPreview->GetVisibleCameraSample();
        mIsSelected = true;
        reserveOffsetSpace(true);
    }
    ++mEpoch;
    mHostOrNull = LudusOpenPoseHost(gameplay::camera::MAX_TRACKING_AGE_US);
    LudusAllowPoseView(mHostOrNull, mView->isChecked());
    mPair->hide();
    mRevoke->show();
    mInstruction->show();
    Refresh();
}

void TrackerControls::calibrate(bool shouldResume)
{
    Refresh();
    if (mHostOrNull == nullptr || mPreview.isNull() == true || mLatest.Sample.Sequence == 0)
    {
        return;
    }
    const bool isCalibrated = shouldResume == true
                                  ? mCamera.Rebase(mPublished, mWorldId, mLatest)
                                  : mCamera.Calibrate(mPreview->GetVisibleCameraSample(), mWorldId, mLatest);
    if (isCalibrated == false)
    {
        mCalibrationFailure = tr("Check the World camera and tracking quality, then retry.");
        mInstruction->setText(mCalibrationFailure);
        return;
    }
    mCalibrationFailure.clear();
    mOffset->hide();
    LudusMarkPoseHost(mHostOrNull);
    armNotification();
    ++mEpoch;
    Refresh();
}

void TrackerControls::beginCheck(bool shouldMeasure)
{
    Refresh();
    if (mHostOrNull != nullptr && mCamera.IsTracking() == true)
    {
        LudusBeginPoseCheck(mHostOrNull, shouldMeasure);
        Refresh();
    }
}

void TrackerControls::showGuidance(const QString& message, const QString& prompt, bool canSetMark)
{
    const bool hasPose = mLatest.Sample.Sequence != 0;
    const bool isLive = mCamera.IsTracking();
    const bool isChecking = prompt.isEmpty() == false;
    const bool canResume = hasPose == true && mHasShot == true && isLive == false;
    const bool shouldShowDetails = hasPose == true && mDetails->isChecked() == true;
    mInstruction->show();
    mDetails->setVisible(hasPose);
    mInformation->setVisible(shouldShowDetails);
    mCalibrate->setVisible(hasPose == true && isChecking == false &&
                           ((isLive == false && canResume == false) || shouldShowDetails == true));
    mCalibrate->setText(mHasShot == true ? tr("Reframe from World view") : tr("Calibrate from current view"));
    mResume->setVisible(canResume);
    mMovement->setVisible(isLive == true && isChecking == false);
    mTravel->setVisible(isLive == true && isChecking == false);
    mEndCheck->setVisible(isChecking);
    mSetMark->setVisible(isLive == true && canSetMark == true);

    if (hasPose == false)
    {
        mInstruction->setText(message);
    }
    else if (mCalibrationFailure.isEmpty() == false)
    {
        mInstruction->setText(mCalibrationFailure);
    }
    else if (canResume == true)
    {
        mInstruction->setText(
            tr("Shot paused · Tracking is back. Hold the iPad still and choose Resume here to keep this framing."));
    }
    else if (isLive == false)
    {
        mInstruction->setText(tr("4 of 4 · Frame your subject in the World view. Hold the iPad where you want to "
                                 "start, then calibrate once."));
    }
    else
    {
        mInstruction->setText(
            isChecking == true ? prompt : tr("Live · Starting position set. Move the iPad to frame your shot."));
    }
}

void TrackerControls::Refresh(bool isExtraction)
{
    if (mHostOrNull == nullptr)
    {
        return;
    }
    Snapshot snapshot;
    LudusReadPoseHost(mHostOrNull, &snapshot, isExtraction, ReadStatus, ReadPose);
    if (snapshot.HasEnded == true)
    {
        revoke();
        mInstruction->setText(snapshot.Message);
        return;
    }
    const bool hasMeasurement = snapshot.Latest.Sample.Sequence != 0;
    if (hasMeasurement == false || snapshot.Latest.Holds != mLatest.Holds)
    {
        hold();
    }
    mLatest = snapshot.Latest;
    mApprove->setVisible(snapshot.CanApprove);

    if (snapshot.Port != 0)
    {
        if (mPort != snapshot.Port)
        {
            mPort = snapshot.Port;
            mOffer = snapshot.Message;
            showOffer();
            mInstruction->hide();
            mPairing->show();
            mRevoke->setText(tr("Cancel pairing"));
        }
        mCountdown->setText(tr("Code expires in %1 s").arg(snapshot.SecondsRemaining));
        return;
    }
    if (mPort != 0)
    {
        clearOffer();
    }
    showGuidance(snapshot.Message, snapshot.Prompt, snapshot.CanSetMark);
    const QString viewDetail = refreshView();
    if (hasMeasurement == true)
    {
        snapshot.Message += tr(" · age %1 µs ± %2 · discarded %3 · holds %4")
                                .arg(mLatest.NowUs - mLatest.Sample.CaptureUs)
                                .arg(mLatest.UncertaintyUs)
                                .arg(snapshot.Discarded)
                                .arg(mLatest.Holds);
    }
    if (viewDetail.isEmpty() == false)
    {
        snapshot.Message += QStringLiteral("\n") + viewDetail;
    }
    mInformation->setText(snapshot.Message);
}

QString TrackerControls::refreshView()
{
    ViewReport report;
    LudusReadPoseView(mHostOrNull, &report, ReadView);
    mView->setText(report.Label);
    mViewNotice->setText(report.Notice);
    // Visible before approval, which also grants the picture while this is on.
    mView->show();
    return report.Detail;
}

gameplay::camera::CameraSample TrackerControls::Sample()
{
    Refresh(mCamera.IsTracking());
    gameplay::camera::CameraSample shot = mPublished;
    if (mCamera.IsTracking() == true && mCamera.Present(mLatest, mWorldId, shot) == false)
    {
        ++mEpoch;
    }
    return shot;
}

void TrackerControls::ShowOnTracker(const QImage& image, uint64 worldRevision)
{
    if (mHostOrNull == nullptr || image.isNull() == true || LudusHasPoseViewer(mHostOrNull) == false)
    {
        return;
    }
    // Format_RGB32 stores B, G, R, X bytes on every little-endian Mac.
    const QImage pixels = image.convertToFormat(QImage::Format_RGB32);
    LudusShowPoseView(mHostOrNull,
                      pixels.constBits(),
                      static_cast<isize>(pixels.bytesPerLine()),
                      pixels.width(),
                      pixels.height(),
                      worldRevision,
                      mCamera.IsTracking());
}

void TrackerControls::Published(const gameplay::camera::CameraSample& shot)
{
    mPublished = shot;
    if (mCamera.IsTracking() == false || mHostOrNull == nullptr)
    {
        return;
    }
    mHasShot = true;
    LudusPublishPoseHost(mHostOrNull);
    const foundation::math::Vector3 offset = mCamera.GetShotOffset(shot);
    constexpr float32 CENTIMETRES_PER_METRE = 100.0F;
    const int32 right = qRound(offset.X * CENTIMETRES_PER_METRE);
    const int32 up = qRound(offset.Y * CENTIMETRES_PER_METRE);
    const int32 forward = qRound(-offset.Z * CENTIMETRES_PER_METRE);
    mOffset->setText(tr("Shot from start · %1 · %2 · %3")
                         .arg((right < 0 ? tr("Left %1 cm") : tr("Right %1 cm")).arg(qAbs(right)),
                              (up < 0 ? tr("Down %1 cm") : tr("Up %1 cm")).arg(qAbs(up)),
                              (forward < 0 ? tr("Back %1 cm") : tr("Forward %1 cm")).arg(qAbs(forward))));
    mOffset->show();
}
} // namespace ludus::editor
