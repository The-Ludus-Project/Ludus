#include "internal/camera_composition_preview.h"

#include "internal/render_preview.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/director.hpp>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>

namespace ludus::editor
{
namespace
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint64;
using foundation::usize;

constexpr char DIALOG_NAME[] = "cameraCompositionPreview";
constexpr usize SUBJECT_COUNT = 2;
constexpr float32 SAFE_MARGIN = 0.1F;
constexpr float32 INITIAL_DOLLY_LIMIT = 12;
constexpr float32 MAXIMUM_PREVIEW_DOLLY = 10000;
constexpr float32 DEMO_IMPULSE_SECONDS = 0.65F;
constexpr float32 DEMO_ROLL_RADIANS = 0.12F;
constexpr int32 FRAME_INTERVAL_MILLISECONDS = 16;
constexpr float64 SECONDS_PER_NANOSECOND = 1.0e-9;

QDoubleSpinBox* MakeScalar(QWidget& inoutParent, float64 maximum, float64 value)
{
    QDoubleSpinBox* field = new QDoubleSpinBox(&inoutParent);
    field->setRange(0, maximum);
    field->setValue(value);
    field->setKeyboardTracking(false);
    return field;
}

bool TryResolveFramingTarget(const RenderScene& scene, const QString& id, camera::CameraFramingTarget& outTarget)
{
    math::Aabb3 boundsWorld;
    if (id.isEmpty() == true || scene.TryGetBounds(id, boundsWorld) == false)
    {
        return false;
    }
    const math::Vector3 centerWorld = boundsWorld.Min * 0.5F + boundsWorld.Max * 0.5F;
    const float32 radius = math::Length(boundsWorld.Max * 0.5F - boundsWorld.Min * 0.5F);
    if (math::IsFinite(centerWorld) == false || math::IsFinite(radius) == false)
    {
        return false;
    }
    outTarget =
    {
        .CenterWorld = {static_cast<float64>(centerWorld.X),
                        static_cast<float64>(centerWorld.Y),
                        static_cast<float64>(centerWorld.Z)},
        .Radius = radius,
    };
    return true;
}

class CompositionDialog final : public QDialog
{
public:
    CompositionDialog(RenderPreview& inoutPreview, QWidget& inoutParent)
        : QDialog(&inoutParent), mPreview(inoutPreview), mFirst(new QComboBox(this)), mSecond(new QComboBox(this)),
          mHorizontal(MakeScalar(*this, 1, 0.5)), mVertical(MakeScalar(*this, 1, 0.5)),
          mDolly(MakeScalar(*this,
                            static_cast<float64>(MAXIMUM_PREVIEW_DOLLY),
                            static_cast<float64>(INITIAL_DOLLY_LIMIT))),
          mLens(MakeScalar(*this, static_cast<float64>(MAXIMUM_PREVIEW_DOLLY), 0)), mRoll(MakeScalar(*this, 1, 1)),
          mMessage(new QLabel(this)), mReadout(new QLabel(this))
    {
        setObjectName(QString::fromLatin1(DIALOG_NAME));
        setWindowTitle(QStringLiteral("Camera Composition Preview"));
        setAttribute(Qt::WA_DeleteOnClose);
        const camera::CameraSample& initial = mPreview.GetVisibleCameraSample();
        mDefinition.Pose = initial.Pose;
        mDefinition.Lens = initial.Lens;
        mDefinition.Framing =
        {
            .IsEnabled = true,
            .SafeRectangle = { .Minimum = {SAFE_MARGIN, SAFE_MARGIN}, .Maximum = {1 - SAFE_MARGIN, 1 - SAFE_MARGIN} },
            .MaximumDolly = INITIAL_DOLLY_LIMIT,
        };
        QFormLayout* form = new QFormLayout(this);
        mSecond->addItem(QStringLiteral("None"));
        for (const PreviewObject& object : mPreview.Scene().Objects)
        {
            if (object.Id.isEmpty() == false && mFirst->findData(object.Id) < 0)
            {
                const QString name = object.Name.isEmpty() == true ? object.Id : object.Name;
                mFirst->addItem(name, object.Id);
                mSecond->addItem(name, object.Id);
            }
        }
        const bool isOrthographic = initial.Lens.Projection == camera::CameraProjection::OrthographicFinite;
        if (isOrthographic == false)
        {
            mLens->setMaximum(static_cast<float64>(math::kPiF));
        }
        mLens->setSpecialValueText(QStringLiteral("Locked"));
        form->addRow(QStringLiteral("First subject"), mFirst);
        form->addRow(QStringLiteral("Second subject"), mSecond);
        form->addRow(QStringLiteral("Composition X"), mHorizontal);
        form->addRow(QStringLiteral("Composition Y"), mVertical);
        form->addRow(QStringLiteral("Maximum dolly (world units)"), mDolly);
        form->addRow(isOrthographic == true ? QStringLiteral("Maximum vertical span (world units)")
                                            : QStringLiteral("Maximum vertical FOV (radians)"),
                     mLens);
        form->addRow(QStringLiteral("Roll strength"), mRoll);
        mMessage->setWordWrap(true);
        mMessage->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        mMessage->setFocusPolicy(Qt::StrongFocus);
        form->addRow(mMessage);
        mReadout->setWordWrap(true);
        mReadout->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        mReadout->setFocusPolicy(Qt::StrongFocus);
        form->addRow(mReadout);

        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
        QPushButton* impulse = buttons->addButton(QStringLiteral("Play roll impulse"), QDialogButtonBox::ActionRole);
        form->addRow(buttons);
        connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this]() { apply(); });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(impulse, &QPushButton::clicked, this, [this]() { playImpulse(); });
        connect(&mTimer, &QTimer::timeout, this, [this]() { advance(); });
        connect(this, &QObject::destroyed, &mPreview, &RenderPreview::ClearCameraCompositionPreview);
        connect(&mPreview, &QObject::destroyed, this, [this]() {
            mTimer.stop();
            setEnabled(false);
            close();
        });
        mClock.start();
        mTimer.start(FRAME_INTERVAL_MILLISECONDS);
        apply();
    }

private:
    bool tryGetTargets(const QString& first,
                       const QString& second,
                       foundation::StaticArray<camera::CameraFramingTarget, SUBJECT_COUNT>& outTargets,
                       usize& outCount)
    {
        if (TryResolveFramingTarget(mPreview.Scene(), first, outTargets[0]) == false ||
            (second.isEmpty() == false &&
             (first == second || TryResolveFramingTarget(mPreview.Scene(), second, outTargets[1]) == false)))
        {
            mMessage->setText(
                QStringLiteral("Choose one or two different subjects with geometry in the current World."));
            return false;
        }
        outCount = second.isEmpty() == true ? 1 : SUBJECT_COUNT;
        return true;
    }

    camera::CameraStatus
    update(camera::CameraDirector& inoutDirector, const QString& first, const QString& second, float64 deltaSeconds)
    {
        const QSize extent = mPreview.GetDrawableSize();
        if (extent.width() <= 0 || extent.height() <= 0)
        {
            return camera::CameraStatus::InvalidInput;
        }
        foundation::StaticArray<camera::CameraFramingTarget, SUBJECT_COUNT> targets{};
        usize count = 0;
        if (tryGetTargets(first, second, targets, count) == false)
        {
            return camera::CameraStatus::MissingTarget;
        }
        camera::CameraSample sample;
        camera::CameraDirectorTrace trace;
        const camera::CameraFrameInput input
        {
            .DeltaSeconds = deltaSeconds,
            .ViewportAspect = static_cast<float32>(extent.width()) / static_cast<float32>(extent.height()),
            .FramingTargets = {targets.GetData(), count},
        };
        const camera::CameraStatus status = inoutDirector.TryUpdate(input, sample, &trace);
        if (status != camera::CameraStatus::Success)
        {
            mMessage->setText(QStringLiteral(
                "The camera edit could not be rendered. Reduce the dolly or lens limit and apply again."));
            return status;
        }
        mPreview.SetCameraCompositionPreview(sample);
        const camera::CameraFramingTrace& framing = trace.Framing;
        const QString fit =
            framing.Status == camera::CameraFramingStatus::Fits
                ? QStringLiteral("Fits inside the safe rectangle.")
                : QStringLiteral("Framing limited. Allow more dolly or a wider lens, or move the composition point.");
        QString readout = QStringLiteral("%1\nSafe rectangle (%2, %3) to (%4, %5).")
                              .arg(fit)
                              .arg(static_cast<float64>(framing.SafeRectangle.Minimum.X))
                              .arg(static_cast<float64>(framing.SafeRectangle.Minimum.Y))
                              .arg(static_cast<float64>(framing.SafeRectangle.Maximum.X))
                              .arg(static_cast<float64>(framing.SafeRectangle.Maximum.Y));
        if (framing.HasProjection == true)
        {
            readout += QStringLiteral("\nProjected bounds (%1, %2) to (%3, %4). Composition residual (%5, %6).")
                           .arg(static_cast<float64>(framing.ProjectedBounds.Minimum.X))
                           .arg(static_cast<float64>(framing.ProjectedBounds.Minimum.Y))
                           .arg(static_cast<float64>(framing.ProjectedBounds.Maximum.X))
                           .arg(static_cast<float64>(framing.ProjectedBounds.Maximum.Y))
                           .arg(static_cast<float64>(framing.CompositionResidual.X))
                           .arg(static_cast<float64>(framing.CompositionResidual.Y));
        }
        mReadout->setText(readout);
        return status;
    }

    void apply()
    {
        camera::CameraRigDefinition definition = mDefinition;
        ++definition.Revision;
        definition.Framing.Composition = {static_cast<float32>(mHorizontal->value()),
                                          static_cast<float32>(mVertical->value())};
        definition.Framing.MaximumDolly = static_cast<float32>(mDolly->value());
        definition.Framing.MaximumVerticalExtent = static_cast<float32>(mLens->value());
        camera::CameraDirector candidate = mDirector;
        const bool isAccepted = mHasAccepted == true
                                    ? candidate.TryEditBaseRig(definition) == camera::CameraEditField::None
                                    : candidate.SetBaseRig(
                                    {
                                        .Definition = definition,
                                    }) == camera::CameraStatus::Success;
        if (isAccepted == false)
        {
            mMessage->setText(QStringLiteral("Set X and Y strictly inside the safe rectangle. Lock the lens or set a "
                                             "maximum at least as wide as the original lens."));
            return;
        }
        if (candidate.TrySetComfort({ .Roll = static_cast<float32>(mRoll->value()) }) != camera::CameraStatus::Success)
        {
            mMessage->setText(QStringLiteral("Choose a roll strength between 0 and 1."));
            return;
        }
        const QString first = mFirst->currentData().toString();
        const QString second = mSecond->currentData().toString();
        if (update(candidate, first, second, 0) != camera::CameraStatus::Success)
        {
            return;
        }
        mDefinition = definition;
        mDirector = candidate;
        mAcceptedFirst = first;
        mAcceptedSecond = second;
        mHasAccepted = true;
        mMessage->clear();
    }

    void playImpulse()
    {
        if (mHasAccepted == false)
        {
            mMessage->setText(QStringLiteral("Apply a valid camera preview before playing an impulse."));
            return;
        }
        if (mDirector.AddImpulse(
        {
            .EventId = mNextImpulse,
            .DurationSeconds = DEMO_IMPULSE_SECONDS,
            .RotationLocal = {0, 0, DEMO_ROLL_RADIANS},
        }) != camera::CameraStatus::Success)
        {
            mMessage->setText(QStringLiteral("Wait for the active roll impulses to finish and try again."));
            return;
        }
        ++mNextImpulse;
        mMessage->clear();
    }

    void advance()
    {
        const float64 seconds = static_cast<float64>(mClock.nsecsElapsed()) * SECONDS_PER_NANOSECOND;
        mClock.restart();
        if (mHasAccepted == true)
        {
            static_cast<void>(update(mDirector, mAcceptedFirst, mAcceptedSecond, seconds));
        }
    }

    RenderPreview& mPreview;
    camera::CameraDirector mDirector{};
    camera::CameraRigDefinition mDefinition{};
    QString mAcceptedFirst;
    QString mAcceptedSecond;
    QElapsedTimer mClock;
    QTimer mTimer;
    uint64 mNextImpulse = 1;
    bool mHasAccepted = false;
    QComboBox* const mFirst;
    QComboBox* const mSecond;
    QDoubleSpinBox* const mHorizontal;
    QDoubleSpinBox* const mVertical;
    QDoubleSpinBox* const mDolly;
    QDoubleSpinBox* const mLens;
    QDoubleSpinBox* const mRoll;
    QLabel* const mMessage;
    QLabel* const mReadout;
};
} // namespace

void ShowCameraCompositionPreview(RenderPreview& inoutPreview, QWidget& inoutParent)
{
    QDialog* existingOrNull =
        inoutParent.findChild<QDialog*>(QString::fromLatin1(DIALOG_NAME), Qt::FindDirectChildrenOnly);
    if (existingOrNull != nullptr)
    {
        existingOrNull->raise();
        existingOrNull->activateWindow();
        return;
    }
    CompositionDialog* dialog = new CompositionDialog(inoutPreview, inoutParent);
    dialog->show();
}
} // namespace ludus::editor
