#include "internal/tracker_controls.h"

#include "internal/render_preview.h"

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/tracking.hpp>

#include <QHBoxLayout>
#include <QHostAddress>
#include <QLabel>
#include <QNetworkInterface>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

namespace ludus::editor
{
using foundation::float32;
using foundation::float64;
using foundation::uint16;
using foundation::uint64;

namespace
{
struct Snapshot final
{
    QString Message;
    LiveMeasurement Latest;
    uint64 Discarded = 0;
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
                uint64 discarded)
{
    LUDUS_ASSERT(context != nullptr && text != nullptr);
    Snapshot& snapshot = *static_cast<Snapshot*>(context);
    snapshot.Message = QString::fromUtf8(text);
    snapshot.Port = port;
    snapshot.CanApprove = canApprove;
    snapshot.HasEnded = hasEnded;
    snapshot.Latest.Holds = holds;
    snapshot.Discarded = discarded;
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

extern "C" void* LudusOpenPoseHost(uint64 maximumAgeUs);
extern "C" void LudusClosePoseHost(void* handle);
extern "C" void LudusApprovePoseHost(void* handle);
extern "C" void LudusMarkPoseHost(void* handle);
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
    buttons->addWidget(mRevoke);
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

void TrackerControls::hold()
{
    if (mCamera.IsTracking() == true)
    {
        mCamera.Hold();
        ++mEpoch;
    }
}

void TrackerControls::revoke()
{
    hold();
    if (mHostOrNull != nullptr)
    {
        LudusClosePoseHost(mHostOrNull);
        mHostOrNull = nullptr;
    }
    mLatest = {};
    mInformation->setText(tr("Sharing revoked. Pair iPad again to resume."));
    mPair->show();
    mRevoke->hide();
    mApprove->hide();
    mCalibrate->hide();
    mResume->hide();
}

void TrackerControls::Stop()
{
    revoke();
    mInformation->clear();
    mHasShot = false;
    mIsSelected = false;
    ++mEpoch;
}

void TrackerControls::pair()
{
    if (mPreview.isNull() == true || mHostOrNull != nullptr)
    {
        return;
    }
    QStringList addresses;
    const QList<QHostAddress> local = QNetworkInterface::allAddresses();
    for (const QHostAddress& address : local)
    {
        if (address.protocol() == QAbstractSocket::IPv4Protocol && address.isLoopback() == false)
        {
            addresses.append(address.toString());
        }
    }
    if (addresses.isEmpty() == true)
    {
        mInformation->setText(tr("Join the iPad’s local IPv4 network and choose Pair iPad again."));
        return;
    }
    mAddresses = addresses.join(QStringLiteral(", "));
    if (mIsSelected == false)
    {
        mPublished = mPreview->GetVisibleCameraSample();
        mIsSelected = true;
    }
    ++mEpoch;
    mHostOrNull = LudusOpenPoseHost(gameplay::camera::MAX_TRACKING_AGE_US);
    mPair->hide();
    mRevoke->show();
    Refresh();
}

void TrackerControls::calibrate(bool shouldResume)
{
    Refresh();
    if (mPreview.isNull() == true || mLatest.Sample.Sequence == 0)
    {
        return;
    }
    const bool isCalibrated = shouldResume == true
                                  ? mCamera.Rebase(mPublished, mWorldId, mLatest)
                                  : mCamera.Calibrate(mPreview->GetVisibleCameraSample(), mWorldId, mLatest);
    if (isCalibrated == false)
    {
        mInformation->setText(tr("Check the World camera and tracking quality, then calibrate again."));
        return;
    }
    LudusMarkPoseHost(mHostOrNull);
    ++mEpoch;
    Refresh();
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
        mInformation->setText(snapshot.Message);
        return;
    }
    const bool hasMeasurement = snapshot.Latest.Sample.Sequence != 0;
    if (hasMeasurement == false || snapshot.Latest.Holds != mLatest.Holds)
    {
        hold();
    }
    mLatest = snapshot.Latest;
    mApprove->setVisible(snapshot.CanApprove);
    mCalibrate->setVisible(hasMeasurement);
    mResume->setVisible(hasMeasurement == true && mHasShot == true && mCamera.IsTracking() == false);
    if (snapshot.Port != 0)
    {
        mInformation->setText(tr("Mac IP %1 · Port %2 · Enter IP:port on iPad\nOne-use key (2 min)  %3")
                                  .arg(mAddresses)
                                  .arg(snapshot.Port)
                                  .arg(snapshot.Message));
        return;
    }
    if (hasMeasurement == true)
    {
        snapshot.Message += tr(" · age %1 µs ± %2 · discarded %3 · holds %4")
                                .arg(mLatest.NowUs - mLatest.Sample.CaptureUs)
                                .arg(mLatest.UncertaintyUs)
                                .arg(snapshot.Discarded)
                                .arg(mLatest.Holds);
        if (mCamera.IsTracking() == false)
        {
            snapshot.Message += mHasShot == true ? tr(" · Held. Resume here.") : tr(" · Calibrate to begin.");
        }
    }
    mInformation->setText(snapshot.Message);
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

void TrackerControls::Published(const gameplay::camera::CameraSample& shot)
{
    mPublished = shot;
    mHasShot = mHasShot == true || mCamera.IsTracking() == true;
}
} // namespace ludus::editor
