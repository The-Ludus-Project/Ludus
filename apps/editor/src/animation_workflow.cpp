#include "internal/animation_workflow.h"

#include "internal/animation_preview.h"
#include "internal/document_history.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineF>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace character_demo;
namespace math = foundation::math;
constexpr int MILLIS = 1000;
constexpr float64 MILLIMETRES_PER_METRE = 1000;
constexpr int END_TIME = static_cast<int>(CLIP_SECONDS * MILLIS);
constexpr int FRAME_MS = 16;
constexpr int PRECISION = 4;
constexpr int TIMELINE_DECIMALS = 3;
constexpr int HALF_TURN = 180;
constexpr int INITIAL_ORBIT = 55;
constexpr int HANDLE_RADIUS = 18;
constexpr int PANEL_WIDTH = 325;
constexpr int WINDOW_WIDTH = 960;
constexpr int WINDOW_HEIGHT = 670;
constexpr int STATUS_HEIGHT = 80;
constexpr float64 STEP = 0.01;
constexpr float64 WEIGHT_STEP = 0.1;

QPushButton* MakeButton(QWidget& inoutParent, const QString& label, const QString& name)
{
    QPushButton* button = new QPushButton(label, &inoutParent);
    button->setObjectName(name);
    button->setAutoDefault(false);
    return button;
}
QDoubleSpinBox* AddField(QFormLayout& inoutForm,
                         const QString& label,
                         const QString& name,
                         float64 minimum,
                         float64 maximum,
                         float64 step = STEP)
{
    QDoubleSpinBox* field = new QDoubleSpinBox;
    field->setObjectName(name);
    field->setDecimals(PRECISION);
    field->setRange(minimum, maximum);
    field->setSingleStep(step);
    field->setKeyboardTracking(false);
    inoutForm.addRow(label, field);
    return field;
}

class AnimationDialog final : public QDialog
{
public:
    AnimationDialog(QWidget& inoutParent, const QString& descriptor, const QString& toolingRoot);
    void reject() override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void buildPanel(QVBoxLayout& inoutPanel);
    void buildTransport(QVBoxLayout& inoutLayout);
    void reflect();
    void change();
    void apply(const AnimationEdit& edit);
    void moveHistory(bool shouldRedo);
    void seek(int milliseconds);
    void stop();
    void save();
    void resetDrag();
    [[nodiscard]] bool display(const AnimationEdit& edit, int milliseconds);
    QByteArray mRoot;
    AnimationPreview mPreview;
    DocumentHistory<AnimationEdit> mHistory;
    AnimationEdit mEdit;
    AnimationEdit mSaved;
    AnimationEdit mDrag;
    content::Digest mDigest;
    bool mHasFile = false;
    bool mIsReflecting = false;
    bool mIsDragging = false;
    QPointF mStart;
    QElapsedTimer mClock;
    QTimer mTimer;
    int mStartTime = 0;
    QComboBox mMode;
    QStackedWidget mPages;
    QCheckBox mTurn;
    QCheckBox mAlign;
    QCheckBox mPin;
    QCheckBox mTrace;
    QCheckBox mFrame;
    QDoubleSpinBox* mPeakOrNull = nullptr;
    QDoubleSpinBox* mWindowOrNull = nullptr;
    QDoubleSpinBox* mWeightOrNull = nullptr;
    QDoubleSpinBox* mBendOrNull = nullptr;
    QDoubleSpinBox* mXOrNull = nullptr;
    QDoubleSpinBox* mYOrNull = nullptr;
    QDoubleSpinBox* mZOrNull = nullptr;
    QSlider mOrbit{Qt::Horizontal};
    QSlider mTime{Qt::Horizontal};
    QPushButton mPlay;
    QPushButton mUndo;
    QPushButton mRedo;
    QPushButton mSave;
    QLabel mStatus;
};

AnimationDialog::AnimationDialog(QWidget& inoutParent, const QString& descriptor, const QString& toolingRoot)
    : QDialog(&inoutParent), mRoot(QFileInfo(descriptor).absolutePath().toUtf8()), mPreview(*this)
{
    setWindowTitle(QStringLiteral("Character Animation · %1[*]").arg(QFileInfo(descriptor).absoluteDir().dirName()));
    setObjectName(QStringLiteral("animationDialog"));
    resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* workspace = new QHBoxLayout;
    layout->addLayout(workspace, 1);
    workspace->addWidget(&mPreview, 1);
    QWidget* panel = new QWidget(this);
    panel->setFixedWidth(PANEL_WIDTH);
    workspace->addWidget(panel);
    QVBoxLayout* controls = new QVBoxLayout(panel);
    buildPanel(*controls);
    buildTransport(*layout);
    mPreview.installEventFilter(this);
    const QDir root(toolingRoot);
    QString path = root.filePath(QStringLiteral("tests/scenes/characters/neutral-human"));
    if (QFileInfo::exists(path) == false)
    {
        path = root.filePath(QStringLiteral("share/Ludus/examples/character-demo/assets/neutral-human"));
    }
    const content::Status read = ReadAnimationEdit(mRoot.constData(), mEdit, mDigest);
    mHasFile = read == content::Status::Ok;
    mSaved = mEdit;
    if ((read != content::Status::NotFound && mHasFile == false) || mPreview.Load(path) == false ||
        display(mEdit, qRound(mEdit.PeakSeconds * MILLIS)) == false)
    {
        panel->setEnabled(false);
        mTime.setEnabled(false);
        mPlay.setEnabled(false);
        mStatus.setEnabled(true);
        mStatus.setText(
            QStringLiteral(
                "Cannot open character-animation.json. Check the project file and A5 rig in %1, then reopen. %2")
                .arg(path, mStatus.text()));
        return;
    }
    reflect();
}

void AnimationDialog::buildPanel(QVBoxLayout& inoutPanel)
{
    mMode.setObjectName(QStringLiteral("clip"));
    mMode.addItems({QStringLiteral("Reach · left wrist"), QStringLiteral("Walk · upper-body carry")});
    inoutPanel.addWidget(&mMode);
    QWidget* reach = new QWidget;
    QFormLayout* form = new QFormLayout(reach);
    mPeakOrNull = AddField(*form, QStringLiteral("Pose time (s)"), QStringLiteral("peak"), 0, CLIP_SECONDS);
    mWindowOrNull = AddField(*form, QStringLiteral("Half-window (s)"), QStringLiteral("window"), MIN_HALF_WINDOW, 1);
    // The slider seeks in whole milliseconds. Every authored pose time must be reachable.
    mPeakOrNull->setDecimals(TIMELINE_DECIMALS);
    mWindowOrNull->setDecimals(TIMELINE_DECIMALS);
    constexpr float64 LIMIT = static_cast<float64>(MAX_OFFSET_METRES);
    mXOrNull = AddField(*form, QStringLiteral("World ΔX (m)"), QStringLiteral("worldX"), -LIMIT, LIMIT);
    mYOrNull = AddField(*form, QStringLiteral("World ΔY (m)"), QStringLiteral("worldY"), -LIMIT, LIMIT);
    mZOrNull = AddField(*form, QStringLiteral("World ΔZ (m)"), QStringLiteral("worldZ"), -LIMIT, LIMIT);
    mBendOrNull =
        AddField(*form, QStringLiteral("Elbow X (rad)"), QStringLiteral("bend"), -MAX_BEND_RADIANS, MAX_BEND_RADIANS);
    mPin.setText(QStringLiteral("Pin right sole · 0–2 s"));
    mPin.setObjectName(QStringLiteral("pin"));
    form->addRow(&mPin);
    mTrace.setText(QStringLiteral("Show wrist path while paused"));
    mTrace.setChecked(true);
    mTrace.setObjectName(QStringLiteral("trace"));
    form->addRow(&mTrace);
    QPushButton* clear = MakeButton(*this, QStringLiteral("Clear correction"), QStringLiteral("clear"));
    form->addRow(clear);
    connect(clear, &QPushButton::clicked, this, [this]() {
        AnimationEdit edit = mEdit;
        edit.OffsetWorld = {};
        edit.BendRadians = 0;
        apply(edit);
    });
    mPages.addWidget(reach);
    QWidget* walk = new QWidget;
    QFormLayout* layer = new QFormLayout(walk);
    mWeightOrNull = AddField(*layer, QStringLiteral("Carry weight"), QStringLiteral("carry"), 0, 1, WEIGHT_STEP);
    mTurn.setObjectName(QStringLiteral("turn"));
    mAlign.setObjectName(QStringLiteral("align"));
    mTurn.setText(QStringLiteral("Turn at 1.25× cadence"));
    mAlign.setText(QStringLiteral("Align to foot strikes"));
    layer->addRow(&mTurn);
    layer->addRow(&mAlign);
    mPages.addWidget(walk);
    inoutPanel.addWidget(&mPages);
    inoutPanel.addStretch();
    mStatus.setWordWrap(true);
    mStatus.setTextFormat(Qt::PlainText);
    mStatus.setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus.setMinimumHeight(STATUS_HEIGHT);
    mStatus.setObjectName(QStringLiteral("animationStatus"));
    inoutPanel.addWidget(&mStatus);
    mUndo.setText(QStringLiteral("Undo"));
    mRedo.setText(QStringLiteral("Redo"));
    mSave.setText(QStringLiteral("Save"));
    mUndo.setShortcut(QKeySequence::Undo);
    mRedo.setShortcut(QKeySequence::Redo);
    mSave.setShortcut(QKeySequence::Save);
    mUndo.setObjectName(QStringLiteral("undoAnimation"));
    mRedo.setObjectName(QStringLiteral("redoAnimation"));
    mSave.setObjectName(QStringLiteral("saveAnimation"));
    QHBoxLayout* actions = new QHBoxLayout;
    for (QPushButton* button : {&mUndo, &mRedo, &mSave})
    {
        button->setAutoDefault(false);
        actions->addWidget(button);
    }
    inoutPanel.addLayout(actions);
    connect(&mUndo, &QPushButton::clicked, this, [this]() { moveHistory(false); });
    connect(&mRedo, &QPushButton::clicked, this, [this]() { moveHistory(true); });
    connect(&mSave, &QPushButton::clicked, this, &AnimationDialog::save);
    connect(&mMode, &QComboBox::currentIndexChanged, this, &AnimationDialog::change);
    for (QDoubleSpinBox* field : {mPeakOrNull, mWindowOrNull, mXOrNull, mYOrNull, mZOrNull, mBendOrNull, mWeightOrNull})
    {
        connect(field, &QDoubleSpinBox::valueChanged, this, &AnimationDialog::change);
    }
    for (QCheckBox* box : {&mTurn, &mPin, &mAlign})
    {
        connect(box, &QCheckBox::toggled, this, &AnimationDialog::change);
    }
    connect(&mTrace, &QCheckBox::clicked, this, [this]() { seek(mTime.value()); });
}

void AnimationDialog::buildTransport(QVBoxLayout& inoutLayout)
{
    QHBoxLayout* view = new QHBoxLayout;
    view->addWidget(new QLabel(QStringLiteral("Orbit"), this));
    mOrbit.setRange(-HALF_TURN, HALF_TURN);
    mOrbit.setObjectName(QStringLiteral("orbit"));
    view->addWidget(&mOrbit, 1);
    mFrame.setObjectName(QStringLiteral("frameElbow"));
    mFrame.setText(QStringLiteral("Frame elbow"));
    view->addWidget(&mFrame);
    inoutLayout.addLayout(view);
    const auto updateView = [this]() { mPreview.SetView(mOrbit.value(), mFrame.isChecked()); };
    connect(&mOrbit, &QSlider::valueChanged, this, updateView);
    connect(&mFrame, &QCheckBox::toggled, this, updateView);
    mOrbit.setValue(INITIAL_ORBIT);
    QHBoxLayout* transport = new QHBoxLayout;
    mTime.setRange(0, END_TIME);
    mTime.setObjectName(QStringLiteral("timeline"));
    mPlay.setText(QStringLiteral("Play"));
    mPlay.setAutoDefault(false);
    mPlay.setObjectName(QStringLiteral("playAnimation"));
    transport->addWidget(&mPlay);
    transport->addWidget(&mTime, 1);
    QPushButton* peak = MakeButton(*this, QStringLiteral("Go to pose"), QStringLiteral("goToPose"));
    transport->addWidget(peak);
    inoutLayout.addLayout(transport);
    connect(peak, &QPushButton::clicked, this, [this]() {
        stop();
        seek(qRound(mEdit.PeakSeconds * MILLIS));
    });
    connect(&mTime, &QSlider::sliderPressed, this, &AnimationDialog::stop);
    connect(&mTime, &QSlider::valueChanged, this, &AnimationDialog::seek);
    connect(&mPlay, &QPushButton::clicked, this, [this]() {
        if (mTimer.isActive() == true)
        {
            stop();
            seek(mTime.value());
            return;
        }
        mClock.start();
        mStartTime = mTime.value();
        mPlay.setText(QStringLiteral("Pause"));
        mTimer.start(FRAME_MS);
    });
    connect(&mTimer, &QTimer::timeout, this, [this]() {
        seek(static_cast<int>((mStartTime + mClock.elapsed()) % END_TIME));
    });
}

void AnimationDialog::stop()
{
    mTimer.stop();
    mPlay.setText(QStringLiteral("Play"));
}

void AnimationDialog::reflect()
{
    mIsReflecting = true;
    mMode.setCurrentIndex(mEdit.IsWalking == true ? 1 : 0);
    mPages.setCurrentIndex(mMode.currentIndex());
    mWeightOrNull->setValue(mEdit.CarryWeight);
    mTurn.setChecked(mEdit.ShouldTurn);
    mAlign.setChecked(mEdit.ShouldAlign);
    mPeakOrNull->setValue(mEdit.PeakSeconds);
    mWindowOrNull->setValue(mEdit.HalfWindowSeconds);
    mXOrNull->setValue(static_cast<float64>(mEdit.OffsetWorld.X));
    mYOrNull->setValue(static_cast<float64>(mEdit.OffsetWorld.Y));
    mZOrNull->setValue(static_cast<float64>(mEdit.OffsetWorld.Z));
    mBendOrNull->setValue(mEdit.BendRadians);
    mPin.setChecked(mEdit.ShouldPin);
    mUndo.setEnabled(mHistory.CanUndo());
    mRedo.setEnabled(mHistory.CanRedo());
    setWindowModified(mEdit != mSaved);
    mSave.setEnabled(mHasFile == false || mEdit != mSaved);
    mIsReflecting = false;
}

bool AnimationDialog::display(const AnimationEdit& edit, int milliseconds)
{
    uint64 revision = 0;
    const EditResult result = mPreview.Stage(edit,
                                             static_cast<float64>(milliseconds) / MILLIS,
                                             mTimer.isActive() == false && mTrace.isChecked() == true,
                                             revision);
    const QString residual = QStringLiteral("Wrist %1 mm   ·   Sole %2 mm")
                                 .arg(static_cast<float64>(result.HandError) * MILLIMETRES_PER_METRE, 0, 'f', 2)
                                 .arg(static_cast<float64>(result.SoleError) * MILLIMETRES_PER_METRE, 0, 'f', 2);
    if (result.ErrorOrNull != nullptr)
    {
        mStatus.setText(QString::fromUtf8(result.ErrorOrNull) + QStringLiteral("\n") + residual);
        return false;
    }
    if (mPreview.Present(revision) == false)
    {
        return false;
    }
    const QSignalBlocker blocker(mTime);
    mTime.setValue(milliseconds);
    mStatus.setText(
        edit.IsWalking == true
            ? QStringLiteral("Carry affects the chest and its children. Set weight to zero for the base walk.")
            : residual + QStringLiteral("\nDrag the blue wrist at the pose time. Escape cancels a drag."));
    return true;
}

void AnimationDialog::seek(int milliseconds)
{
    if (mPreview.GetFrame().Revision == 0)
    {
        return;
    }
    if (display(mIsDragging == true ? mDrag : mEdit, milliseconds) == false)
    {
        stop();
        const QSignalBlocker blocker(mTime);
        mTime.setValue(qRound(mPreview.GetFrame().Seconds * MILLIS));
    }
}

void AnimationDialog::change()
{
    if (mIsReflecting == true || mIsDragging == true)
    {
        return;
    }
    AnimationEdit edit = mEdit;
    edit.IsWalking = mMode.currentIndex() == 1;
    edit.ShouldTurn = mTurn.isChecked();
    edit.ShouldAlign = mAlign.isChecked();
    edit.ShouldPin = mPin.isChecked();
    // The displayed fields can round saved values. Preserve every untouched value exactly.
    if (sender() == mPeakOrNull)
    {
        edit.PeakSeconds = mPeakOrNull->value();
    }
    if (sender() == mWindowOrNull)
    {
        edit.HalfWindowSeconds = mWindowOrNull->value();
    }
    if (sender() == mWeightOrNull)
    {
        edit.CarryWeight = mWeightOrNull->value();
    }
    if (sender() == mBendOrNull)
    {
        edit.BendRadians = mBendOrNull->value();
    }
    if (sender() == mXOrNull)
    {
        edit.OffsetWorld.X = static_cast<float32>(mXOrNull->value());
    }
    if (sender() == mYOrNull)
    {
        edit.OffsetWorld.Y = static_cast<float32>(mYOrNull->value());
    }
    if (sender() == mZOrNull)
    {
        edit.OffsetWorld.Z = static_cast<float32>(mZOrNull->value());
    }
    apply(edit);
}

void AnimationDialog::apply(const AnimationEdit& edit)
{
    stop();
    const int time = edit.IsWalking == true ? mTime.value() : qRound(edit.PeakSeconds * MILLIS);
    DocumentHistory<AnimationEdit> history = mHistory;
    if ((edit == mEdit || history.Commit(mEdit, edit, false, "Edit character animation") == true) &&
        display(edit, time) == true)
    {
        mHistory = history;
        mEdit = edit;
    }
    reflect();
}

void AnimationDialog::moveHistory(bool shouldRedo)
{
    stop();
    mIsDragging = false;
    DocumentHistory<AnimationEdit> history = mHistory;
    AnimationEdit next = mEdit;
    if ((shouldRedo == true ? history.Redo(next) : history.Undo(next)) == true && display(next, mTime.value()) == true)
    {
        mEdit = next;
        mHistory = history;
        reflect();
    }
}

void AnimationDialog::save()
{
    if (mIsDragging == true)
    {
        return;
    }
    stop();
    const content::Status result =
        SaveAnimationEdit(mRoot.constData(), mEdit, mHasFile == true ? &mDigest : nullptr, mDigest);
    if (result != content::Status::Ok)
    {
        mStatus.setText(QStringLiteral("Could not save character-animation.json. Check write access and reconcile any "
                                       "external changes before retrying. Your edit is still open."));
        return;
    }
    mSaved = mEdit;
    mHasFile = true;
    reflect();
    mStatus.setText(QStringLiteral("Saved character-animation.json in this project."));
}

void AnimationDialog::resetDrag()
{
    mIsDragging = false;
    seek(mTime.value());
}
void AnimationDialog::reject()
{
    if (mIsDragging == true)
    {
        resetDrag();
        return;
    }
    stop();
    if (mEdit != mSaved && QMessageBox::question(this,
                                                 QStringLiteral("Discard animation changes?"),
                                                 QStringLiteral("Discard unsaved edits to character-animation.json?"),
                                                 QMessageBox::Discard | QMessageBox::Cancel,
                                                 QMessageBox::Cancel) != QMessageBox::Discard)
    {
        return;
    }
    QDialog::reject();
}

bool AnimationDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != &mPreview || mEdit.IsWalking == true || mPreview.GetFrame().Revision == 0)
    {
        return false;
    }
    if (event->type() == QEvent::MouseButtonPress)
    {
        const QMouseEvent* mouse = static_cast<QMouseEvent*>(event);
        const QPointF marker = mPreview.Project(mPreview.GetFrame().Sample.WristWorld);
        if (mouse->button() == Qt::LeftButton && QLineF(marker, mouse->position()).length() <= HANDLE_RADIUS)
        {
            if (mTimer.isActive() == false)
            {
                seek(qRound(mEdit.PeakSeconds * MILLIS));
            }
            mDrag = mEdit;
            mStart = mouse->position();
            mIsDragging = true;
            return true;
        }
    }
    if (mIsDragging == true && event->type() == QEvent::UngrabMouse)
    {
        resetDrag();
        return false;
    }
    if (mIsDragging == true && (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonRelease))
    {
        const QMouseEvent* mouse = static_cast<QMouseEvent*>(event);
        AnimationEdit next = mEdit;
        next.OffsetWorld = next.OffsetWorld + mPreview.UnprojectDelta(mouse->position() - mStart);
        if (event->type() == QEvent::MouseButtonRelease)
        {
            mIsDragging = false;
            apply(next);
            if (mEdit != next)
            {
                const QString failure = mStatus.text();
                seek(mTime.value());
                mStatus.setText(failure);
            }
        }
        else
        {
            if (display(next, mTime.value()) == true)
            {
                mDrag = next;
            }
            else
            {
                stop();
            }
        }
        return true;
    }
    return false;
}
} // namespace

void OpenAnimationWorkflow(QWidget& inoutParent, const QString& descriptor, const QString& toolingRoot)
{
    if (descriptor.isEmpty() == true || QFileInfo(descriptor).isFile() == false)
    {
        QMessageBox::information(&inoutParent,
                                 QStringLiteral("Character Animation"),
                                 QStringLiteral("Open a project first to choose where to save the animation."));
        return;
    }
    AnimationDialog* dialog = new AnimationDialog(inoutParent, descriptor, toolingRoot);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}
} // namespace ludus::editor
