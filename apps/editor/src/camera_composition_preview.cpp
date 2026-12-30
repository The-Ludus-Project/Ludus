#include "internal/camera_composition_preview.h"

#include "internal/camera_composition_evidence.h"
#include "internal/render_preview.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/comfort_trial.hpp>
#include <ludus/gameplay/camera/director.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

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
constexpr float32 DEMO_IMPULSE_SECONDS = 0.65F;
constexpr float32 DEMO_ROLL_RADIANS = 0.12F;
constexpr int32 FRAME_INTERVAL_MILLISECONDS = 16;
constexpr float64 SECONDS_PER_NANOSECOND = 1.0e-9;
constexpr float64 FIELD_STEP = 0.05;
/// Turn of the two lateral views in radians.
constexpr float32 LATERAL_TURN = 0.6F;
/// Views are compared again at most this often while subjects move: each comparison traces the scene's triangles.
constexpr float64 SELECTION_INTERVAL_SECONDS = 0.25;
constexpr float64 MAXIMUM_LAG_SECONDS = 2;
/// Route placement in subject radii: the camera distance, and the travel per second.
constexpr float32 ROUTE_ARM_RADII = 6;
constexpr float32 ROUTE_SPEED_RADII = 4;
constexpr float32 ROUTE_MAXIMUM_PITCH = 1.2F;

using Subjects = foundation::StaticArray<camera::CameraFramingTarget, SUBJECT_COUNT>;
using Views = foundation::StaticArray<camera::CameraSample, camera::MAX_CAMERA_FRAMING_CANDIDATES>;

/// Turns of the compared views about the group. Indices stay the same between comparisons.
constexpr foundation::StaticArray<float32, camera::MAX_CAMERA_FRAMING_CANDIDATES> VIEW_TURNS{{
    0,
    LATERAL_TURN,
    -LATERAL_TURN,
    math::kPiF,
}};

/// What the user asked for. Accepted and rejected edits are whole values.
struct CompositionRequest final
{
    QStringList SubjectIds;
    QStringList SubjectNames;
    camera::CameraScreenOrder Order = camera::CameraScreenOrder::Any;
    bool AreOtherViewsAllowed = true;
    float32 MinimumVisibleWeight = 0;
    camera::CameraFramingParameters Framing{};
    camera::CameraComfortSettings Comfort{};
};

/// Director, chosen view and its evidence: everything one accepted edit replaces.
struct CompositionState final
{
    camera::CameraDirector Director;
    camera::CameraRigDefinition Definition{};
    CompositionRequest Request{};
    Subjects Targets{};
    float32 ViewportAspect = 0;
    QByteArray SceneIdentity;
    /// Sequencer transforms and hidden objects the evidence saw; they change occluders without a new scene.
    uint64 SequenceRevision = 0;
    usize View = camera::NO_CAMERA_FRAMING_CANDIDATE;
    camera::CameraFramingOutcome Outcome = camera::CameraFramingOutcome::Accepted;
    QString Visibility;
};

QString GetViewName(usize view)
{
    switch (view)
    {
        case 0:
            return QStringLiteral("original view");
        case 1:
            return QStringLiteral("view turned to the right side");
        case 2:
            return QStringLiteral("view turned to the left side");
        default:
            return QStringLiteral("view from the opposite side");
    }
}

QString GetEventName(camera::CameraTrialEvent event)
{
    switch (event)
    {
        case camera::CameraTrialEvent::None:
            return QStringLiteral("not started");
        case camera::CameraTrialEvent::Travel:
            return QStringLiteral("straight travel");
        case camera::CameraTrialEvent::TravelChange:
            return QStringLiteral("sudden turn without look input");
        case camera::CameraTrialEvent::ManualLook:
            return QStringLiteral("recorded look");
        case camera::CameraTrialEvent::Follow:
            return QStringLiteral("travel after the look");
        case camera::CameraTrialEvent::Impulse:
            return QStringLiteral("impulse and recovery");
        case camera::CameraTrialEvent::Finished:
            return QStringLiteral("finished");
    }
    return {};
}

QString FormatPercent(float64 fraction)
{
    constexpr float64 PERCENT = 100;
    return QStringLiteral("%1%").arg(qRound(fraction * PERCENT));
}

/// Text the user can select, copy and reach with Tab.
QLabel* MakeReadout(QWidget& inoutParent, const char* name, const QString& accessibleName)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(QString::fromLatin1(name));
    label->setAccessibleName(accessibleName);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->setFocusPolicy(Qt::StrongFocus);
    return label;
}

/// Object name, upper limit and first value of a number field that starts at zero.
struct ScalarField final
{
    const char* Name = "";
    float64 Maximum = 1;
    float64 Value = 0;
};

QDoubleSpinBox* MakeScalar(QWidget& inoutParent, const ScalarField& description)
{
    QDoubleSpinBox* field = new QDoubleSpinBox(&inoutParent);
    field->setObjectName(QString::fromLatin1(description.Name));
    field->setDecimals(COMPOSITION_DECIMALS);
    field->setSingleStep(FIELD_STEP);
    field->setRange(0, description.Maximum);
    field->setValue(description.Value);
    field->setKeyboardTracking(false);
    return field;
}

QComboBox* MakeChoice(QWidget& inoutParent, const char* name)
{
    QComboBox* field = new QComboBox(&inoutParent);
    field->setObjectName(QString::fromLatin1(name));
    return field;
}

QPushButton* MakeButton(QWidget& inoutParent, const char* name, const QString& text)
{
    QPushButton* button = new QPushButton(text, &inoutParent);
    button->setObjectName(QString::fromLatin1(name));
    button->setAutoDefault(false);
    return button;
}

class CompositionDialog final : public QDialog
{
public:
    CompositionDialog(RenderPreview& inoutPreview, QWidget& inoutParent)
        : QDialog(&inoutParent), mPreview(inoutPreview), mNominalView(inoutPreview.GetVisibleCameraSample()),
          mFirst(MakeChoice(*this, "cameraCompositionFirst")), mSecond(MakeChoice(*this, "cameraCompositionSecond")),
          mOrder(MakeChoice(*this, "cameraCompositionOrder")),
          mOtherViews(new QCheckBox(QStringLiteral("Allow other sides of the group"), this)),
          mVisible(MakeScalar(*this, { .Name = "cameraCompositionVisible", .Maximum = 1, .Value = 0 })),
          mHorizontal(MakeScalar(*this, { .Name = "cameraCompositionX", .Maximum = 1, .Value = 0.5 })),
          mVertical(MakeScalar(*this, { .Name = "cameraCompositionY", .Maximum = 1, .Value = 0.5 })),
          mDolly(MakeScalar(*this,
                            {
                                .Name = "cameraCompositionDolly",
                                .Maximum = static_cast<float64>(MAXIMUM_PREVIEW_DOLLY),
                                .Value = static_cast<float64>(INITIAL_DOLLY_LIMIT),
                            })),
          mLens(MakeScalar(
              *this,
              { .Name = "cameraCompositionLens", .Maximum = static_cast<float64>(MAXIMUM_PREVIEW_DOLLY), .Value = 0 })),
          mRoll(MakeScalar(*this, { .Name = "cameraCompositionRoll", .Maximum = 1, .Value = 1 })),
          mMessage(MakeReadout(*this, "cameraCompositionMessage", QStringLiteral("Camera edit result"))),
          mReadout(MakeReadout(*this, "cameraCompositionReadout", QStringLiteral("Framing readout"))),
          mLag(MakeScalar(*this, { .Name = "cameraCompositionLag", .Maximum = MAXIMUM_LAG_SECONDS, .Value = 0 })),
          mHasImpulse(new QCheckBox(QStringLiteral("Include the roll impulse"), this)),
          mRunRoute(MakeButton(*this, "cameraCompositionRunRoute", QStringLiteral("&Run route"))),
          mStopRoute(MakeButton(*this, "cameraCompositionStopRoute", QStringLiteral("&Stop route"))),
          mRouteReadout(MakeReadout(*this, "cameraCompositionRouteReadout", QStringLiteral("Route readout")))
    {
        setObjectName(QString::fromLatin1(DIALOG_NAME));
        setWindowTitle(QStringLiteral("Camera Composition Preview"));
        setAttribute(Qt::WA_DeleteOnClose);
        fillChoices();
        buildLayout();
        connect(&mPreview, &QObject::destroyed, this, [this]() {
            mTimer.stop();
            mTrial.Stop();
            mIsPreviewDestroyed = true;
            setEnabled(false);
            close();
        });
        connect(&mPreview, &RenderPreview::SequencePreviewChanged, this, [this]() {
            if (mTrial.IsRunning() == true && mIsMovingSubject == false)
            {
                // The Sequencer took over the drawn transforms, so they are no longer the route's to clear.
                mTrial.Stop();
                mRouteSubjectId.clear();
                leaveRoute();
                showRouteState();
            }
        });
        connect(&mTimer, &QTimer::timeout, this, [this]() { advance(); });
        mClock.start();
        mTimer.start(FRAME_INTERVAL_MILLISECONDS);
        apply();
        showRouteState();
    }

    ~CompositionDialog() override
    {
        restoreSubject();
        if (mIsPreviewDestroyed == false)
        {
            mPreview.ClearCameraCompositionPreview();
        }
    }
    CompositionDialog(const CompositionDialog&) = delete;
    CompositionDialog& operator=(const CompositionDialog&) = delete;

private:
    void fillChoices()
    {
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
        mOrder->addItem(QStringLiteral("Any"), static_cast<int32>(camera::CameraScreenOrder::Any));
        mOrder->addItem(QStringLiteral("First subject on the left"),
                        static_cast<int32>(camera::CameraScreenOrder::FirstLeftOfSecond));
        mOrder->addItem(QStringLiteral("First subject on the right"),
                        static_cast<int32>(camera::CameraScreenOrder::FirstRightOfSecond));
        mOtherViews->setObjectName(QStringLiteral("cameraCompositionOtherViews"));
        mOtherViews->setChecked(true);
        mOtherViews->setToolTip(QStringLiteral("When the original view has the wrong order or a blocked subject, cut "
                                               "to a view turned to one side or to the opposite side."));
        mVisible->setSpecialValueText(QStringLiteral("Report only"));
        mVisible->setToolTip(QStringLiteral("Fraction of the subjects, from 0 to 1, that other meshes must not hide."));
        if (isOrthographic() == false)
        {
            mLens->setMaximum(static_cast<float64>(math::kPiF));
        }
        mLens->setSpecialValueText(QStringLiteral("Locked"));
        mHasImpulse->setObjectName(QStringLiteral("cameraCompositionRouteImpulse"));
        mHasImpulse->setChecked(true);
        mHasImpulse->setToolTip(QStringLiteral("Clear it for a control run to compare with."));
        mLag->setToolTip(QStringLiteral("Delay of the followed position in seconds. The look input is never delayed."));
    }

    void buildLayout()
    {
        QVBoxLayout* layout = new QVBoxLayout(this);
        QFormLayout* form = new QFormLayout();
        form->addRow(QStringLiteral("First subject"), mFirst);
        form->addRow(QStringLiteral("Second subject"), mSecond);
        form->addRow(QStringLiteral("Screen order"), mOrder);
        form->addRow(QStringLiteral("Minimum visible"), mVisible);
        form->addRow(QString(), mOtherViews);
        form->addRow(QStringLiteral("Composition X"), mHorizontal);
        form->addRow(QStringLiteral("Composition Y"), mVertical);
        form->addRow(QStringLiteral("Maximum dolly (world units)"), mDolly);
        form->addRow(isOrthographic() == true ? QStringLiteral("Maximum vertical span (world units)")
                                              : QStringLiteral("Maximum vertical FOV (radians)"),
                     mLens);
        form->addRow(QStringLiteral("Roll strength"), mRoll);
        form->addRow(mMessage);
        form->addRow(mReadout);
        layout->addLayout(form);

        QGroupBox* route = new QGroupBox(QStringLiteral("Comfort and follow route"), this);
        QFormLayout* routeForm = new QFormLayout(route);
        routeForm->addRow(QStringLiteral("Follow lag (seconds)"), mLag);
        routeForm->addRow(QString(), mHasImpulse);
        QHBoxLayout* routeButtons = new QHBoxLayout();
        routeButtons->addWidget(mRunRoute);
        routeButtons->addWidget(mStopRoute);
        routeButtons->addStretch();
        routeForm->addRow(routeButtons);
        routeForm->addRow(mRouteReadout);
        layout->addWidget(route);

        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Close, this);
        buttons->button(QDialogButtonBox::Apply)->setObjectName(QStringLiteral("cameraCompositionApply"));
        buttons->button(QDialogButtonBox::Apply)->setDefault(true);
        QPushButton* impulse = MakeButton(*this, "cameraCompositionPlayImpulse", QStringLiteral("&Play roll impulse"));
        buttons->addButton(impulse, QDialogButtonBox::ActionRole);
        layout->addWidget(buttons);
        connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this]() { apply(); });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(impulse, &QPushButton::clicked, this, [this]() { playImpulse(); });
        connect(mRunRoute, &QPushButton::clicked, this, [this]() { runRoute(); });
        connect(mStopRoute, &QPushButton::clicked, this, [this]() { stopRoute(); });
    }

    /// Replace a readout and grow the window when its wrapped lines no longer fit. It never shrinks under the pointer.
    void showText(QLabel& inoutLabel, const QString& text)
    {
        if (inoutLabel.text() == text)
        {
            return;
        }
        inoutLabel.setText(text);
        layout()->activate();
        const int32 needed = layout()->totalHeightForWidth(width());
        if (needed > height())
        {
            resize(width(), needed);
        }
    }

    [[nodiscard]] bool isOrthographic() const
    {
        return mNominalView.Lens.Projection == camera::CameraProjection::OrthographicFinite;
    }

    /// Say why an edit was refused and put the keyboard on the field to change.
    void refuse(QWidget& inoutField, const QString& reason)
    {
        showText(*mMessage,
                 mHasAccepted == true ? reason + QStringLiteral(" The viewport still shows the last accepted camera.")
                                      : reason);
        inoutField.setFocus(Qt::OtherFocusReason);
    }

    [[nodiscard]] bool tryGetAspect(float32& outAspect)
    {
        const QSize extent = mPreview.GetDrawableSize();
        if (extent.width() <= 0 || extent.height() <= 0)
        {
            return false;
        }
        outAspect = static_cast<float32>(extent.width()) / static_cast<float32>(extent.height());
        return true;
    }

    /// Check the fields one at a time, so the message names the field to change and a usable value.
    [[nodiscard]] bool tryReadRequest(CompositionRequest& outRequest)
    {
        CompositionRequest request;
        for (QComboBox* field : {mFirst, mSecond})
        {
            const QString id = field->currentData().toString();
            if (id.isEmpty() == true)
            {
                continue;
            }
            camera::CameraFramingTarget target;
            if (TryResolveFramingTarget(mPreview, id, target) == false)
            {
                refuse(*field,
                       QStringLiteral("“%1” has no visible geometry in the current World. Choose another subject.")
                           .arg(field->currentText()));
                return false;
            }
            if (request.SubjectIds.contains(id) == true)
            {
                refuse(*field,
                       QStringLiteral("“%1” is already the first subject. Choose another second subject or None.")
                           .arg(field->currentText()));
                return false;
            }
            request.SubjectIds.append(id);
            request.SubjectNames.append(field->currentText());
        }
        if (request.SubjectIds.isEmpty() == true)
        {
            refuse(*mFirst, QStringLiteral("This World has no object to frame. Add an object with geometry first."));
            return false;
        }
        request.Order = static_cast<camera::CameraScreenOrder>(mOrder->currentData().toInt());
        if (request.Order != camera::CameraScreenOrder::Any && request.SubjectIds.size() < 2)
        {
            refuse(*mSecond, QStringLiteral("A screen order compares two subjects. Choose a second subject."));
            return false;
        }
        const float64 low = static_cast<float64>(SAFE_MARGIN);
        const float64 high = 1 - low;
        for (QDoubleSpinBox* field : {mHorizontal, mVertical})
        {
            if (field->value() <= low || field->value() >= high)
            {
                refuse(*field,
                       QStringLiteral("Composition %1 is %2, outside the safe rectangle. Set a value between %3 and "
                                      "%4.")
                           .arg(field == mHorizontal ? QStringLiteral("X") : QStringLiteral("Y"))
                           .arg(field->value())
                           .arg(low)
                           .arg(high));
                return false;
            }
        }
        const float64 authored = static_cast<float64>(isOrthographic() == true ? mNominalView.Lens.VerticalSpan
                                                                               : mNominalView.Lens.VerticalFov);
        if (mLens->value() != 0 && mLens->value() < authored)
        {
            refuse(*mLens,
                   QStringLiteral("The maximum lens is %1, narrower than the current view's %2. Set at least %2, or 0 "
                                  "to lock the lens.")
                       .arg(mLens->value())
                       .arg(authored, 0, 'f', COMPOSITION_DECIMALS));
            return false;
        }
        request.AreOtherViewsAllowed = mOtherViews->isChecked();
        request.MinimumVisibleWeight = static_cast<float32>(mVisible->value());
        request.Framing =
        {
            .IsEnabled = true,
            .Composition = {static_cast<float32>(mHorizontal->value()), static_cast<float32>(mVertical->value())},
            .SafeRectangle = { .Minimum = {SAFE_MARGIN, SAFE_MARGIN}, .Maximum = {1 - SAFE_MARGIN, 1 - SAFE_MARGIN} },
            .MaximumDolly = static_cast<float32>(mDolly->value()),
            .MaximumVerticalExtent = static_cast<float32>(mLens->value()),
        };
        request.Comfort.Roll = static_cast<float32>(mRoll->value());
        outRequest = foundation::Move(request);
        return true;
    }

    [[nodiscard]] bool tryResolveTargets(const CompositionRequest& request, Subjects& outTargets) const
    {
        for (qsizetype index = 0; index < request.SubjectIds.size(); ++index)
        {
            if (TryResolveFramingTarget(mPreview, request.SubjectIds[index], outTargets[static_cast<usize>(index)]) ==
                false)
            {
                return false;
            }
        }
        return true;
    }

    /// Compare the allowed views and give the chosen one to the state's director.
    [[nodiscard]] camera::CameraStatus trySelectView(CompositionState& inoutState)
    {
        const CompositionRequest& request = inoutState.Request;
        const usize targetCount = static_cast<usize>(request.SubjectIds.size());
        const foundation::BorrowedView<const camera::CameraFramingTarget> targets{inoutState.Targets.GetData(),
                                                                                  targetCount};
        const bool hasRequirement = request.Order != camera::CameraScreenOrder::Any || request.MinimumVisibleWeight > 0;
        const usize viewCount =
            request.AreOtherViewsAllowed == true && hasRequirement == true ? VIEW_TURNS.GetSize() : 1;
        const usize incumbent = inoutState.View < viewCount ? inoutState.View : camera::NO_CAMERA_FRAMING_CANDIDATE;
        Views views{};
        for (usize index = 0; index < viewCount; ++index)
        {
            views[index] = mNominalView;
            if (index == incumbent)
            {
                // The shown view stays where it is while its subjects move.
                views[index].Pose = inoutState.Definition.Pose;
                continue;
            }
            const camera::CameraStatus status =
                index == 0 ? camera::CameraStatus::Success
                           : camera::TryTurnFramingView(mNominalView, targets, VIEW_TURNS[index], views[index]);
            if (status != camera::CameraStatus::Success)
            {
                return status;
            }
        }
        foundation::StaticArray<camera::CameraVisibilityTarget, SUBJECT_COUNT> regions{};
        for (usize index = 0; index < targetCount; ++index)
        {
            regions[index] =
            {
                .CenterWorld = inoutState.Targets[index].CenterWorld,
                .Radius = inoutState.Targets[index].Radius,
            };
        }
        const SceneOcclusionQueries queries(mPreview, request.SubjectIds);
        camera::CameraFramingSelection selection;
        const camera::CameraStatus status = camera::TrySelectCameraFraming(
            {
                .NominalViews = {views.GetData(), viewCount},
                .Framing = request.Framing,
                .Targets = targets,
                .ViewportAspect = inoutState.ViewportAspect,
                .Order = request.Order,
                .VisibilityTargets = {regions.GetData(), targetCount},
                .QueriesOrNull = &queries,
                .MinimumVisibleWeight = request.MinimumVisibleWeight,
                .Incumbent = incumbent,
            },
            selection);
        if (status != camera::CameraStatus::Success)
        {
            return status;
        }
        const camera::CameraFramingCandidate& chosen = selection.Candidates[selection.Index];
        inoutState.Outcome = chosen.Outcome;
        inoutState.Visibility.clear();
        for (usize index = 0; index < targetCount; ++index)
        {
            camera::CameraVisibilityMeasurement measurement;
            if (camera::TryMeasureCameraVisibility(chosen.Sample.Pose,
                                                   {regions.GetData() + index, 1},
                                                   queries,
                                                   camera::MAX_CAMERA_VISIBILITY_CASTS_PER_EYE,
                                                   measurement) == camera::CameraStatus::Success)
            {
                inoutState.Visibility += QStringLiteral("%1“%2” %3")
                                             .arg(index == 0 ? QString() : QStringLiteral(", "),
                                                  request.SubjectNames[static_cast<qsizetype>(index)],
                                                  FormatPercent(measurement.VisibleWeight));
            }
        }
        const camera::CameraPose& pose = views[selection.Index].Pose;
        if (selection.Index != inoutState.View || pose != inoutState.Definition.Pose)
        {
            camera::CameraRigDefinition definition = inoutState.Definition;
            definition.Pose = pose;
            ++definition.Revision;
            if (inoutState.Director.TryEditBaseRig(definition) != camera::CameraEditField::None)
            {
                return camera::CameraStatus::InvalidInput;
            }
            inoutState.Director.RequestCut();
            inoutState.Definition = definition;
            inoutState.View = selection.Index;
        }
        return camera::CameraStatus::Success;
    }

    /// Publish the state's camera and describe it.
    [[nodiscard]] camera::CameraStatus tryPublish(CompositionState& inoutState, float64 deltaSeconds)
    {
        const usize targetCount = static_cast<usize>(inoutState.Request.SubjectIds.size());
        camera::CameraSample sample;
        camera::CameraDirectorTrace trace;
        const camera::CameraStatus status = inoutState.Director.TryUpdate(
            {
                .DeltaSeconds = deltaSeconds,
                .ViewportAspect = inoutState.ViewportAspect,
                .FramingTargets = {inoutState.Targets.GetData(), targetCount},
            },
            sample,
            &trace);
        if (status != camera::CameraStatus::Success)
        {
            return status;
        }
        mPreview.SetCameraCompositionPreview(sample);
        camera::CameraSample nominal = mNominalView;
        nominal.Pose = inoutState.Definition.Pose;
        const FramingExplanationInput input
        {
            .NominalView = nominal,
            .Framing = inoutState.Request.Framing,
            .Targets = {inoutState.Targets.GetData(), targetCount},
            .Names = inoutState.Request.SubjectNames,
            .ViewportAspect = inoutState.ViewportAspect,
        };
        showText(*mReadout, DescribeFraming(input, trace.Framing) + QLatin1Char('\n') + describeView(inoutState));
        return status;
    }

    [[nodiscard]] static QString describeView(const CompositionState& state)
    {
        const QStringList& names = state.Request.SubjectNames;
        QString text =
            QStringLiteral("Shown: %1. Not hidden by other meshes: %2.").arg(GetViewName(state.View), state.Visibility);
        const QString repair = state.Request.AreOtherViewsAllowed == true
                                   ? QStringLiteral("No compared view meets the shot.")
                                   : QStringLiteral("Allow other sides of the group.");
        if (state.Outcome == camera::CameraFramingOutcome::OrderReversed)
        {
            text +=
                QStringLiteral("\nScreen order not met: “%1” is not on the %2 of “%3”. %4")
                    .arg(names.value(0),
                         state.Request.Order == camera::CameraScreenOrder::FirstLeftOfSecond ? QStringLiteral("left")
                                                                                             : QStringLiteral("right"),
                         names.value(1),
                         repair);
        }
        else if (state.Outcome == camera::CameraFramingOutcome::Occluded)
        {
            text += QStringLiteral("\nOther meshes hide more than the shot allows: %1 must stay visible. %2")
                        .arg(FormatPercent(static_cast<float64>(state.Request.MinimumVisibleWeight)), repair);
        }
        return text;
    }

    void apply()
    {
        if (mTrial.IsRunning() == true)
        {
            stopRoute();
        }
        CompositionState candidate = mAccepted;
        if (tryReadRequest(candidate.Request) == false)
        {
            return;
        }
        if (tryGetAspect(candidate.ViewportAspect) == false ||
            tryResolveTargets(candidate.Request, candidate.Targets) == false)
        {
            refuse(*mFirst, QStringLiteral("The viewport has no size yet. Show it, then apply again."));
            return;
        }
        candidate.SceneIdentity = mPreview.Scene().Identity;
        candidate.SequenceRevision = mPreview.GetSequencePreviewRevision();
        if (mHasAccepted == false)
        {
            candidate.Definition.Pose = mNominalView.Pose;
            candidate.Definition.Lens = mNominalView.Lens;
            candidate.Definition.Framing = candidate.Request.Framing;
            if (candidate.Director.SetBaseRig({ .Definition = candidate.Definition }) != camera::CameraStatus::Success)
            {
                refuse(*mLens,
                       QStringLiteral("The current view cannot be framed. Close this window, choose a perspective or "
                                      "orthographic view and open it again."));
                return;
            }
        }
        else
        {
            candidate.Definition.Framing = candidate.Request.Framing;
            ++candidate.Definition.Revision;
            if (candidate.Director.TryEditBaseRig(candidate.Definition) != camera::CameraEditField::None)
            {
                refuse(*mLens, QStringLiteral("The camera refused these limits. Lock the lens and apply again."));
                return;
            }
        }
        if (candidate.Director.TrySetComfort(candidate.Request.Comfort) != camera::CameraStatus::Success)
        {
            refuse(*mRoll, QStringLiteral("Choose a roll strength between 0 and 1."));
            return;
        }
        if (trySelectView(candidate) != camera::CameraStatus::Success ||
            tryPublish(candidate, 0) != camera::CameraStatus::Success)
        {
            refuse(*mDolly, QStringLiteral("This view cannot be rendered. Reduce Maximum dolly and apply again."));
            return;
        }
        mAccepted = foundation::Move(candidate);
        mSecondsSinceSelection = 0;
        mHasAccepted = true;
        mMessage->clear();
    }

    void playImpulse()
    {
        if (mHasAccepted == false || mTrial.IsRunning() == true)
        {
            showText(*mMessage,
                     mHasAccepted == false ? QStringLiteral("Apply a valid camera preview before playing an impulse.")
                                           : QStringLiteral("The route plays its own impulse. Stop the route first."));
            return;
        }
        if (mAccepted.Director.AddImpulse(
        {
            .EventId = mNextImpulse,
            .DurationSeconds = DEMO_IMPULSE_SECONDS,
            .RotationLocal = {0, 0, DEMO_ROLL_RADIANS},
        }) != camera::CameraStatus::Success)
        {
            showText(*mMessage, QStringLiteral("Wait for the active roll impulses to finish and try again."));
            return;
        }
        ++mNextImpulse;
        mMessage->clear();
    }

    void runRoute()
    {
        if (mTrial.IsRunning() == true)
        {
            stopRoute();
        }
        if (mPreview.HasSequencePreview() == true)
        {
            showText(*mRouteReadout,
                     QStringLiteral("The Sequencer is moving this World. Close its preview, then run the "
                                    "route."));
            return;
        }
        const QString id = mFirst->currentData().toString();
        camera::CameraFramingTarget target;
        if (TryResolveFramingTarget(mPreview, id, target) == false)
        {
            showText(*mRouteReadout, QStringLiteral("Choose a first subject with geometry to follow."));
            mFirst->setFocus(Qt::OtherFocusReason);
            return;
        }
        const float32 radius = target.Radius > 0 ? target.Radius : 1;
        const math::Vector3 forward = math::Rotate(mNominalView.Pose.Orientation, math::Vector3{0, 0, -1});
        camera::CameraTrialSettings settings;
        settings.StartWorld = target.CenterWorld;
        settings.StartView.Yaw = math::Atan2(-forward.X, -forward.Z);
        settings.StartView.Pitch =
            math::Clamp(math::Atan2(forward.Y, math::Length(math::Vector2{forward.X, forward.Z})),
                        -ROUTE_MAXIMUM_PITCH,
                        ROUTE_MAXIMUM_PITCH);
        settings.SpeedPerSecond = ROUTE_SPEED_RADII * radius;
        settings.Rig.Recipe = camera::CameraRecipe::Orbit;
        settings.Rig.Lens = mNominalView.Lens;
        settings.Rig.Orbit.ArmLength = ROUTE_ARM_RADII * radius;
        settings.Rig.Damping.PivotSmoothTimeSeconds = static_cast<float32>(mLag->value());
        settings.Comfort.Roll = static_cast<float32>(mRoll->value());
        settings.HasImpulse = mHasImpulse->isChecked();
        settings.Impulse = { .DurationSeconds = DEMO_IMPULSE_SECONDS, .RotationLocal = {0, 0, DEMO_ROLL_RADIANS} };
        if (mTrial.TryStart(settings) != camera::CameraStatus::Success)
        {
            showText(*mRouteReadout,
                     QStringLiteral("“%1” is too large for the route. Choose a smaller first subject.")
                         .arg(mFirst->currentText()));
            mFirst->setFocus(Qt::OtherFocusReason);
            return;
        }
        mRouteSettings = settings;
        mRouteSubjectId = id;
        mRouteTransforms.clear();
        for (const PreviewObject& object : mPreview.Scene().Objects)
        {
            if (object.Id == id)
            {
                mRouteTransforms.insert(id, object.Transform);
            }
        }
        mClock.restart();
        // Leaving the composed view is a cut, so the renderer must not reuse its history.
        mPreview.ClearCameraCompositionPreview();
        float32 aspect = 0;
        if (tryGetAspect(aspect) == true)
        {
            advanceRoute(0, aspect);
        }
        showRouteState();
    }

    void stopRoute()
    {
        mTrial.Stop();
        leaveRoute();
        showRouteState();
    }

    /// Put the subject back and return to the accepted composition, or to the free camera without one.
    void leaveRoute()
    {
        restoreSubject();
        mPreview.ClearCameraCompositionPreview();
        if (mHasAccepted == true)
        {
            static_cast<void>(tryPublish(mAccepted, 0));
        }
    }

    void restoreSubject()
    {
        if (mRouteSubjectId.isEmpty() == false && mIsPreviewDestroyed == false)
        {
            mRouteSubjectId.clear();
            mIsMovingSubject = true;
            mPreview.SetSequencePreview({});
            mIsMovingSubject = false;
        }
    }

    void advanceRoute(float64 seconds, float32 aspect)
    {
        camera::CameraSample sample;
        if (mTrial.TryAdvance(seconds, aspect, nullptr, sample) != camera::CameraStatus::Success)
        {
            stopRoute();
            return;
        }
        const math::Vector3d moved = mTrial.GetReport().TargetWorld - mRouteSettings.StartWorld;
        SequencePreviewSample shown;
        shown.Transforms = mRouteTransforms;
        for (math::Affine3& transform : shown.Transforms)
        {
            transform.Translation = transform.Translation + math::Vector3{static_cast<float32>(moved.X),
                                                                          static_cast<float32>(moved.Y),
                                                                          static_cast<float32>(moved.Z)};
        }
        mIsMovingSubject = true;
        mPreview.SetSequencePreview(shown);
        mIsMovingSubject = false;
        mPreview.SetCameraCompositionPreview(sample);
        if (mTrial.IsRunning() == false)
        {
            leaveRoute();
        }
        showRouteState();
    }

    void showRouteState()
    {
        const bool isRunning = mTrial.IsRunning();
        // Move the focus first: disabling the focused button would send it to an unrelated field.
        if (isRunning == true && mRunRoute->hasFocus() == true)
        {
            mStopRoute->setEnabled(true);
            mStopRoute->setFocus(Qt::OtherFocusReason);
        }
        else if (isRunning == false && mStopRoute->hasFocus() == true)
        {
            mRunRoute->setEnabled(true);
            mRunRoute->setFocus(Qt::OtherFocusReason);
        }
        mRunRoute->setEnabled(isRunning == false);
        mStopRoute->setEnabled(isRunning);
        const camera::CameraTrialReport& report = mTrial.GetReport();
        if (report.Event == camera::CameraTrialEvent::None)
        {
            showText(*mRouteReadout,
                     QStringLiteral("Moves the first subject on a fixed %1-second route with a turn. "
                                    "Stop it at any time; the World is not changed.")
                         .arg(camera::CAMERA_TRIAL_END_TICK / camera::CAMERA_TRIAL_TICKS_PER_SECOND));
            return;
        }
        const QString state =
            report.IsStopped == true ? QStringLiteral("Stopped during %1") : QStringLiteral("Route: %1");
        const float64 tickSeconds = 1.0 / static_cast<float64>(camera::CAMERA_TRIAL_TICKS_PER_SECOND);
        showText(
            *mRouteReadout,
            QStringLiteral("%1, %2 s. Roll strength %3, follow lag %4 s, impulse %5.\n"
                           "Largest subject shift after the turn %6 of the image height; last outside the %7 band %8 s "
                           "after the turn. Camera cuts: %9.")
                .arg(state.arg(GetEventName(report.Event)))
                .arg(static_cast<float64>(report.Tick) * tickSeconds, 0, 'f', 1)
                .arg(static_cast<float64>(mRouteSettings.Comfort.Roll))
                .arg(static_cast<float64>(mRouteSettings.Rig.Damping.PivotSmoothTimeSeconds))
                .arg(mRouteSettings.HasImpulse == true ? QStringLiteral("on") : QStringLiteral("off"))
                .arg(report.PeakDisplacement, 0, 'f', COMPOSITION_DECIMALS)
                .arg(static_cast<float64>(mRouteSettings.FramingBand))
                .arg(report.SettleSeconds, 0, 'f', 2)
                .arg(report.CutCount));
    }

    void advance()
    {
        const float64 seconds = static_cast<float64>(mClock.nsecsElapsed()) * SECONDS_PER_NANOSECOND;
        mClock.restart();
        float32 aspect = 0;
        if (tryGetAspect(aspect) == false)
        {
            return;
        }
        if (mTrial.IsRunning() == true)
        {
            advanceRoute(seconds, aspect);
            return;
        }
        if (mHasAccepted == false)
        {
            return;
        }
        Subjects targets = mAccepted.Targets;
        if (tryResolveTargets(mAccepted.Request, targets) == false)
        {
            showText(*mMessage,
                     QStringLiteral("A framed subject left the World or was hidden. Choose another subject. "
                                    "The viewport still shows the last accepted camera."));
            return;
        }
        mSecondsSinceSelection += seconds;
        const bool hasMoved = targets[0] != mAccepted.Targets[0] || targets[1] != mAccepted.Targets[1];
        const bool hasChanged = hasMoved == true || aspect != mAccepted.ViewportAspect ||
                                mPreview.Scene().Identity != mAccepted.SceneIdentity ||
                                mPreview.GetSequencePreviewRevision() != mAccepted.SequenceRevision;
        mIsSelectionStale = mIsSelectionStale == true || hasChanged == true;
        CompositionState next = mAccepted;
        next.Targets = targets;
        next.ViewportAspect = aspect;
        next.SceneIdentity = mPreview.Scene().Identity;
        next.SequenceRevision = mPreview.GetSequencePreviewRevision();
        if (mIsSelectionStale == true && mSecondsSinceSelection >= SELECTION_INTERVAL_SECONDS)
        {
            if (trySelectView(next) != camera::CameraStatus::Success)
            {
                return;
            }
            mIsSelectionStale = false;
            mSecondsSinceSelection = 0;
        }
        if (tryPublish(next, seconds) == camera::CameraStatus::Success)
        {
            mAccepted = foundation::Move(next);
        }
    }

    RenderPreview& mPreview;
    const camera::CameraSample mNominalView;
    CompositionState mAccepted{};
    camera::CameraComfortTrial mTrial{};
    camera::CameraTrialSettings mRouteSettings{};
    QHash<QString, math::Affine3> mRouteTransforms;
    QString mRouteSubjectId;
    QElapsedTimer mClock;
    QTimer mTimer;
    float64 mSecondsSinceSelection = 0;
    uint64 mNextImpulse = 1;
    bool mHasAccepted = false;
    bool mIsSelectionStale = false;
    bool mIsMovingSubject = false;
    bool mIsPreviewDestroyed = false;
    QComboBox* const mFirst;
    QComboBox* const mSecond;
    QComboBox* const mOrder;
    QCheckBox* const mOtherViews;
    QDoubleSpinBox* const mVisible;
    QDoubleSpinBox* const mHorizontal;
    QDoubleSpinBox* const mVertical;
    QDoubleSpinBox* const mDolly;
    QDoubleSpinBox* const mLens;
    QDoubleSpinBox* const mRoll;
    QLabel* const mMessage;
    QLabel* const mReadout;
    QDoubleSpinBox* const mLag;
    QCheckBox* const mHasImpulse;
    QPushButton* const mRunRoute;
    QPushButton* const mStopRoute;
    QLabel* const mRouteReadout;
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

void CloseCameraCompositionPreview(QWidget& inoutParent)
{
    delete inoutParent.findChild<QDialog*>(QString::fromLatin1(DIALOG_NAME), Qt::FindDirectChildrenOnly);
}
} // namespace ludus::editor
