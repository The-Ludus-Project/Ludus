// Compare tab: two saved environments previewed at a held camera or along a route. The document changes only through
// this panel's signals. See docs/modules/gameplay/weather.md#compare-seasons-and-weather.
#include "internal/world_environment_comparison_panel.h"

#include "internal/render_preview.h"
#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_earth_time_field.h"
#include "internal/world_weather_start.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace weather = gameplay::weather;
namespace math = foundation::math;
using foundation::float64;
using foundation::int64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

constexpr int64 TICKS_PER_SECOND = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr int64 MILLISECONDS_PER_SECOND = 1000;
/// Time between preview updates; the clock catches up on the ticks in between.
constexpr int CLOCK_INTERVAL_MILLISECONDS = 50;
/// Longest pause the clock catches up on, so a busy Editor never runs a long burst of ticks.
constexpr int64 MAX_CLOCK_STEP_MILLISECONDS = 250;
/// Walking pace along a route, in metres per second.
constexpr float64 WALK_METRES_PER_SECOND = 1.4;
constexpr int ROUTE_SLIDER_STEPS = 1000;
constexpr int MAX_TICK = static_cast<int>(weather::MAX_WEATHER_START_TICK);
constexpr int POSITION_DECIMALS = 1;

/// The channel with its value, then whether the viewport shows it.
constexpr usize CHANNEL_COLUMN_COUNT = 2;

QString GetSlotLetter(usize slot)
{
    return slot == 0 ? u"A"_s : u"B"_s;
}

QString GetSupportText(EnvironmentChannelSupport support)
{
    switch (support)
    {
        case EnvironmentChannelSupport::Shown:
            return QStringLiteral("Shown");
        case EnvironmentChannelSupport::SimulatedOnly:
            return QStringLiteral("Simulated, not drawn");
        case EnvironmentChannelSupport::NotSimulated:
            return QStringLiteral("Not simulated");
        case EnvironmentChannelSupport::Unavailable:
            break;
    }
    return QStringLiteral("Unavailable");
}

QString FormatPosition(const math::Vector3d& positionWorld)
{
    return QStringLiteral("(%1, %2, %3) m")
        .arg(positionWorld.X, 0, 'f', POSITION_DECIMALS)
        .arg(positionWorld.Y, 0, 'f', POSITION_DECIMALS)
        .arg(positionWorld.Z, 0, 'f', POSITION_DECIMALS);
}

QString FormatTick(uint64 tick)
{
    constexpr float64 SECONDS_PER_MINUTE = 60;
    const float64 seconds = static_cast<float64>(tick) / static_cast<float64>(TICKS_PER_SECOND);
    return QStringLiteral("tick %1 (%2 min)").arg(tick).arg(seconds / SECONDS_PER_MINUTE, 0, 'f', 1);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the label a person reads, then the object name.
QPushButton* MakeButton(const QString& text, const QString& name, QWidget& inoutParent)
{
    QPushButton* button = new QPushButton(text, &inoutParent);
    button->setObjectName(name);
    return button;
}

QLabel* MakeText(const QString& name, QWidget& inoutParent)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setWordWrap(true);
    return label;
}

/// Fill a chooser with an entry for ID 0 and one per climate record; an ID the climate lost stays selectable by name.
void FillRecords(QComboBox& inoutChooser, const QString& defaultText, const QJsonArray& records, uint32 selectedId)
{
    inoutChooser.clear();
    inoutChooser.addItem(defaultText, 0);
    for (const QJsonValue record : records)
    {
        inoutChooser.addItem(record.toObject().value("name"_L1).toString(),
                             record.toObject().value("id"_L1).toInteger());
    }
    int index = inoutChooser.findData(static_cast<qint64>(selectedId));
    if (index < 0)
    {
        inoutChooser.addItem(QStringLiteral("Missing (%1)").arg(selectedId), static_cast<qint64>(selectedId));
        index = inoutChooser.count() - 1;
    }
    inoutChooser.setCurrentIndex(index);
}

QString FindRecordName(const QJsonArray& records, uint32 id)
{
    for (const QJsonValue record : records)
    {
        if (record.toObject().value("id"_L1).toInteger() == static_cast<qint64>(id))
        {
            return record.toObject().value("name"_L1).toString();
        }
    }
    return QString::number(id);
}

bool AreViewsEqual(const PreviewStartView& first, const PreviewStartView& second)
{
    return MakeStartViewJson(first) == MakeStartViewJson(second);
}
} // namespace

WorldEnvironmentComparisonPanel::WorldEnvironmentComparisonPanel(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("worldEnvironmentComparison"));
    QVBoxLayout* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    mStatus = MakeText(QStringLiteral("comparisonStatus"), *this);
    mStatus->hide();
    outer->addWidget(mStatus);
    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    QWidget* body = new QWidget(scroll);
    QVBoxLayout* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    buildStateSection(*layout);
    buildPreviewSection(*layout);
    buildRouteSection(*layout);
    buildStartSection(*layout);
    layout->addStretch();
    scroll->setWidget(body);
    outer->addWidget(scroll);
    mClock.setInterval(CLOCK_INTERVAL_MILLISECONDS);
    connect(&mClock, &QTimer::timeout, this, &WorldEnvironmentComparisonPanel::advanceClock);
    rebuildFields();
    refresh();
}

WorldEnvironmentComparisonPanel::~WorldEnvironmentComparisonPanel()
{
    StopPreview();
}

void WorldEnvironmentComparisonPanel::buildStateSection(QVBoxLayout& inoutLayout)
{
    QGroupBox* group = new QGroupBox(QStringLiteral("State"), this);
    QFormLayout* form = new QFormLayout(group);
    form->setRowWrapPolicy(QFormLayout::WrapAllRows);
    QHBoxLayout* slotRow = new QHBoxLayout;
    for (usize i = 0; i < ENVIRONMENT_COMPARISON_STATE_COUNT; ++i)
    {
        mSlotButtons[i] = MakeButton(GetSlotLetter(i), QStringLiteral("comparisonEdit") + GetSlotLetter(i), *group);
        mSlotButtons[i]->setCheckable(true);
        slotRow->addWidget(mSlotButtons[i]);
        connect(mSlotButtons[i], &QPushButton::clicked, this, [this, i]() { selectSlot(i); });
    }
    form->addRow(QStringLiteral("Edit"), slotRow);
    mName = new QLineEdit(group);
    mName->setObjectName(QStringLiteral("comparisonName"));
    mName->setMaxLength(static_cast<int>(MAX_ENVIRONMENT_STATE_NAME_LENGTH));
    form->addRow(QStringLiteral("Name"), mName);
    mTimeHolder = new QVBoxLayout;
    form->addRow(QStringLiteral("Date and time"), mTimeHolder);
    mTick = new QSpinBox(group);
    mTick->setObjectName(QStringLiteral("comparisonTick"));
    mTick->setRange(0, MAX_TICK);
    mTick->setToolTip(QStringLiteral("Climate tick at Play's 60 ticks per second. Clouds have moved since tick 0."));
    form->addRow(QStringLiteral("Weather tick"), mTick);
    mPreset = new QComboBox(group);
    mPreset->setObjectName(QStringLiteral("comparisonPreset"));
    form->addRow(QStringLiteral("Weather"), mPreset);
    mRegion = new QComboBox(group);
    mRegion->setObjectName(QStringLiteral("comparisonRegion"));
    form->addRow(QStringLiteral("Region"), mRegion);
    mCameraText = MakeText(QStringLiteral("comparisonCamera"), *group);
    form->addRow(QStringLiteral("Camera"), mCameraText);
    mUseView = MakeButton(QStringLiteral("Use Current View"), QStringLiteral("comparisonUseView"), *group);
    mUseOtherCamera =
        MakeButton(QStringLiteral("Use Other State's Camera"), QStringLiteral("comparisonUseOtherCamera"), *group);
    form->addRow(mUseView);
    form->addRow(mUseOtherCamera);
    mSave = MakeButton(QStringLiteral("Save State"), QStringLiteral("comparisonSave"), *group);
    mRemove = MakeButton(QStringLiteral("Delete State"), QStringLiteral("comparisonRemove"), *group);
    form->addRow(mSave);
    form->addRow(mRemove);
    inoutLayout.addWidget(group);
    connect(mUseView, &QPushButton::clicked, this, &WorldEnvironmentComparisonPanel::captureView);
    connect(mUseOtherCamera, &QPushButton::clicked, this, [this]() {
        const usize other = 1 - mSlot;
        if (mComparison.HasState[other] == true)
        {
            mFieldCamera = mComparison.States[other].Camera;
            mHasFieldCamera = true;
            refresh();
        }
    });
    connect(mSave, &QPushButton::clicked, this, &WorldEnvironmentComparisonPanel::saveState);
    connect(mRemove, &QPushButton::clicked, this, &WorldEnvironmentComparisonPanel::removeState);
}

void WorldEnvironmentComparisonPanel::buildPreviewSection(QVBoxLayout& inoutLayout)
{
    QGroupBox* group = new QGroupBox(QStringLiteral("Preview"), this);
    QVBoxLayout* layout = new QVBoxLayout(group);
    QHBoxLayout* showRow = new QHBoxLayout;
    for (usize i = 0; i < ENVIRONMENT_COMPARISON_STATE_COUNT; ++i)
    {
        mShowButtons[i] = MakeButton(QStringLiteral("Show ") + GetSlotLetter(i),
                                     QStringLiteral("comparisonShow") + GetSlotLetter(i),
                                     *group);
        mShowButtons[i]->setCheckable(true);
        showRow->addWidget(mShowButtons[i]);
        connect(mShowButtons[i], &QPushButton::clicked, this, [this, i]() { openSlot(i); });
    }
    mLeave = MakeButton(QStringLiteral("Leave Preview"), QStringLiteral("comparisonLeave"), *group);
    layout->addLayout(showRow);
    layout->addWidget(mLeave);
    mReadout = MakeText(QStringLiteral("comparisonReadout"), *group);
    layout->addWidget(mReadout);
    QHBoxLayout* clockRow = new QHBoxLayout;
    mPlay = MakeButton(QStringLiteral("Play"), QStringLiteral("comparisonPlay"), *group);
    mStep = MakeButton(QStringLiteral("Step"), QStringLiteral("comparisonStep"), *group);
    mStepTicks = new QSpinBox(group);
    mStepTicks->setObjectName(QStringLiteral("comparisonStepTicks"));
    mStepTicks->setRange(1, MAX_TICK);
    mStepTicks->setSuffix(QStringLiteral(" tick(s)"));
    mReset = MakeButton(QStringLiteral("Reset"), QStringLiteral("comparisonReset"), *group);
    clockRow->addWidget(mPlay);
    clockRow->addWidget(mReset);
    layout->addLayout(clockRow);
    QHBoxLayout* stepRow = new QHBoxLayout;
    stepRow->addWidget(mStepTicks);
    stepRow->addWidget(mStep);
    layout->addLayout(stepRow);
    QHBoxLayout* jumpRow = new QHBoxLayout;
    mJumpTick = new QSpinBox(group);
    mJumpTick->setObjectName(QStringLiteral("comparisonJumpTick"));
    mJumpTick->setRange(0, MAX_TICK);
    mJumpTick->setPrefix(QStringLiteral("Tick "));
    mJump = MakeButton(QStringLiteral("Jump"), QStringLiteral("comparisonJump"), *group);
    jumpRow->addWidget(mJumpTick);
    jumpRow->addWidget(mJump);
    layout->addLayout(jumpRow);
    mChannels = new QTableWidget(0, static_cast<int>(CHANNEL_COLUMN_COUNT), group);
    mChannels->setObjectName(QStringLiteral("comparisonChannels"));
    mChannels->setHorizontalHeaderLabels({QStringLiteral("Channel"), QStringLiteral("In the viewport")});
    // The sidebar is narrow: both columns share its width, long text wraps, and the table grows to show every row.
    mChannels->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    mChannels->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mChannels->verticalHeader()->hide();
    mChannels->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mChannels->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mChannels->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mChannels->setWordWrap(true);
    layout->addWidget(mChannels);
    connect(mChannels->verticalHeader(), &QHeaderView::sectionResized, this, [this]() { fitChannelTable(); });
    inoutLayout.addWidget(group);
    connect(mLeave, &QPushButton::clicked, this, &WorldEnvironmentComparisonPanel::StopPreview);
    connect(mPlay, &QPushButton::clicked, this, [this]() { setPlaying(mClock.isActive() == false); });
    connect(mStep, &QPushButton::clicked, this, [this]() {
        setPlaying(false);
        jumpTo(
            math::Min(mSession.GetTick() + static_cast<uint64>(mStepTicks->value()), weather::MAX_WEATHER_START_TICK));
    });
    connect(mJump, &QPushButton::clicked, this, [this]() { jumpTo(static_cast<uint64>(mJumpTick->value())); });
    connect(mReset, &QPushButton::clicked, this, [this]() {
        setPlaying(false);
        jumpTo(mSession.GetState().Weather.Tick);
    });
}

void WorldEnvironmentComparisonPanel::buildRouteSection(QVBoxLayout& inoutLayout)
{
    QGroupBox* group = new QGroupBox(QStringLiteral("Route"), this);
    QVBoxLayout* layout = new QVBoxLayout(group);
    mRouteText = MakeText(QStringLiteral("comparisonRoute"), *group);
    layout->addWidget(mRouteText);
    mAddPoint = MakeButton(QStringLiteral("Add Current View"), QStringLiteral("comparisonAddPoint"), *group);
    mClearRoute = MakeButton(QStringLiteral("Clear Route"), QStringLiteral("comparisonClearRoute"), *group);
    layout->addWidget(mAddPoint);
    layout->addWidget(mClearRoute);
    mFollowRoute = new QCheckBox(QStringLiteral("Look from the route"), group);
    mFollowRoute->setObjectName(QStringLiteral("comparisonFollowRoute"));
    layout->addWidget(mFollowRoute);
    mRoutePosition = new QSlider(Qt::Horizontal, group);
    mRoutePosition->setObjectName(QStringLiteral("comparisonRoutePosition"));
    mRoutePosition->setRange(0, ROUTE_SLIDER_STEPS);
    layout->addWidget(mRoutePosition);
    mWalk = new QCheckBox(QStringLiteral("Walk while playing"), group);
    mWalk->setObjectName(QStringLiteral("comparisonWalk"));
    layout->addWidget(mWalk);
    inoutLayout.addWidget(group);
    connect(mAddPoint, &QPushButton::clicked, this, &WorldEnvironmentComparisonPanel::addRoutePoint);
    connect(mClearRoute, &QPushButton::clicked, this, [this]() {
        WorldEnvironmentComparison comparison = mComparison;
        comparison.Route.clear();
        Q_EMIT ComparisonChanged(comparison, "Clear Comparison Route");
    });
    connect(mFollowRoute, &QCheckBox::toggled, this, [this]() {
        presentSession();
        refresh();
    });
    connect(mRoutePosition, &QSlider::valueChanged, this, [this](int value) {
        mRouteDistance = MeasureEnvironmentRoute(mComparison.Route) * value / ROUTE_SLIDER_STEPS;
        presentSession();
    });
}

void WorldEnvironmentComparisonPanel::buildStartSection(QVBoxLayout& inoutLayout)
{
    QGroupBox* group = new QGroupBox(QStringLiteral("Starting state"), this);
    QVBoxLayout* layout = new QVBoxLayout(group);
    mStartText = MakeText(QStringLiteral("comparisonStart"), *group);
    mUseAsStart =
        MakeButton(QStringLiteral("Use Preview as Starting State"), QStringLiteral("comparisonUseAsStart"), *group);
    mClearStart = MakeButton(QStringLiteral("Start at the Schedule"), QStringLiteral("comparisonClearStart"), *group);
    layout->addWidget(mStartText);
    layout->addWidget(mUseAsStart);
    layout->addWidget(mClearStart);
    inoutLayout.addWidget(group);
    connect(mUseAsStart, &QPushButton::clicked, this, [this]() {
        if (mSession.IsOpen() == true)
        {
            setPlaying(false);
            Q_EMIT StartRequested(mSession.MakeCurrentState());
        }
    });
    connect(mClearStart, &QPushButton::clicked, this, &WorldEnvironmentComparisonPanel::StartCleared);
}

void WorldEnvironmentComparisonPanel::SetWorld(const QJsonObject& world, bool canAuthor)
{
    if (mWorld == world && mCanAuthor == canAuthor)
    {
        return;
    }
    WorldEnvironmentComparison comparison;
    QString error;
    if (TryReadWorldEnvironmentComparison(world.value(WORLD_ENVIRONMENT_COMPARISON), comparison, error) == false)
    {
        ShowStatus(error);
    }
    // Unsaved fields survive edits elsewhere in the World.
    const bool hasNewFields = mWorld.value(WORLD_ENVIRONMENT_COMPARISON) != world.value(WORLD_ENVIRONMENT_COMPARISON) ||
                              mWorld.value(WORLD_CLIMATE) != world.value(WORLD_CLIMATE) ||
                              mWorld.value(WORLD_EARTH_OBSERVER) != world.value(WORLD_EARTH_OBSERVER);
    mWorld = world;
    mCanAuthor = canAuthor;
    mComparison = foundation::Move(comparison);
    if (mSession.IsOpen() == true)
    {
        // Keep the tick; a state saved again supplies its new values.
        const uint64 tick = mSession.GetTick();
        const WorldEnvironmentState state =
            mComparison.HasState[mPreviewSlot] == true ? mComparison.States[mPreviewSlot] : WorldEnvironmentState{};
        if (canAuthor == false || mComparison.HasState[mPreviewSlot] == false ||
            mSession.TryOpen(mWorld, state, error) == false || mSession.TryJumpTo(tick, error) == false)
        {
            StopPreview();
            if (error.isEmpty() == false)
            {
                ShowStatus(QStringLiteral("The preview ended. %1").arg(error));
            }
        }
        else
        {
            presentSession();
        }
    }
    if (hasNewFields == true)
    {
        rebuildFields();
    }
    refresh();
}

void WorldEnvironmentComparisonPanel::SetPreview(RenderPreview* previewOrNull)
{
    if (mPreview == previewOrNull)
    {
        return;
    }
    StopPreview();
    if (mPreview.isNull() == false)
    {
        disconnect(mPreview, nullptr, this, nullptr);
    }
    mPreview = previewOrNull;
    if (previewOrNull != nullptr)
    {
        // Choosing a built-in view or the project's render graph changes what the viewport shows of the preview.
        connect(previewOrNull, &RenderPreview::Changed, this, [this]() {
            if (mSession.IsOpen() == true && mPreview.isNull() == false &&
                mPreview->IsProjectGraphShown() != mWasProjectGraphShown)
            {
                refreshReadout();
            }
        });
    }
    refresh();
}

void WorldEnvironmentComparisonPanel::StopPreview()
{
    setPlaying(false);
    if (mPreview.isNull() == false)
    {
        mPreview->ClearEnvironmentPreview();
        mPreview->ReleaseView();
    }
    if (mSession.IsOpen() == true)
    {
        mSession.Close();
        refresh();
    }
}

void WorldEnvironmentComparisonPanel::ShowStatus(const QString& message)
{
    mStatus->setText(message);
    mStatus->setVisible(message.isEmpty() == false);
}

void WorldEnvironmentComparisonPanel::selectSlot(usize slot)
{
    mSlot = slot;
    ShowStatus({});
    rebuildFields();
    refresh();
}

void WorldEnvironmentComparisonPanel::rebuildFields()
{
    WorldEnvironmentState state;
    const QJsonObject observer = GetWorldEarthObserver(mWorld);
    mHasFieldCamera = mComparison.HasState[mSlot];
    if (mHasFieldCamera == true)
    {
        state = mComparison.States[mSlot];
        mFieldCamera = state.Camera;
    }
    else
    {
        // A new state starts from the World's own start.
        QString error;
        state.Name = QStringLiteral("State ") + GetSlotLetter(mSlot);
        state.UtcDays = observer.value(WORLD_CELESTIAL_TIME).toDouble();
        static_cast<void>(TryReadWorldWeatherStart(mWorld.value(WORLD_WEATHER_START), state.Weather, error));
    }
    mName->setText(state.Name);
    mTick->setValue(static_cast<int>(state.Weather.Tick));
    delete mTimeOrNull;
    mTimeOrNull =
        new WorldEarthTimeField(state.UtcDays, observer.value(WORLD_CELESTIAL_TIME_ZONE).toString(u"UTC"_s), *this);
    mTimeOrNull->setObjectName(QStringLiteral("comparisonTime"));
    mTimeHolder->addWidget(mTimeOrNull);
    const QJsonObject climate = mWorld.value(WORLD_CLIMATE).toObject();
    FillRecords(*mPreset,
                QStringLiteral("Follow the schedule"),
                climate.value("presets"_L1).toArray(),
                state.Weather.HeldPresetId);
    FillRecords(*mRegion, QStringLiteral("Whole World"), climate.value("regions"_L1).toArray(), state.Weather.RegionId);
}

WorldEnvironmentState WorldEnvironmentComparisonPanel::readFields() const
{
    WorldEnvironmentState state;
    state.Name = mName->text().trimmed();
    state.UtcDays = mTimeOrNull->GetDaysSinceEpoch();
    state.Weather =
    {
        .Tick = static_cast<uint64>(mTick->value()),
        .HeldPresetId = static_cast<uint32>(mPreset->currentData().toLongLong()),
        .RegionId = static_cast<uint32>(mRegion->currentData().toLongLong()),
    };
    state.Camera = mFieldCamera;
    state.ClimateFingerprint = makeCurrentFingerprint();
    return state;
}

QString WorldEnvironmentComparisonPanel::makeCurrentFingerprint() const
{
    weather::WeatherSimulation simulation;
    QString error;
    return TryMountWorldWeather(mWorld, {}, simulation, error) == true
               ? MakeClimateFingerprintText(simulation.GetClimate())
               : QString();
}

void WorldEnvironmentComparisonPanel::captureView()
{
    if (mPreview.isNull() == true || mPreview->TryDescribeStartView(mFieldCamera) == false)
    {
        ShowStatus(QStringLiteral("The current view cannot be saved. Switch the viewport to a perspective view, then "
                                  "try again."));
        return;
    }
    mHasFieldCamera = true;
    ShowStatus({});
    refresh();
}

void WorldEnvironmentComparisonPanel::saveState()
{
    if (mHasFieldCamera == false)
    {
        captureView();
        if (mHasFieldCamera == false)
        {
            return;
        }
    }
    const WorldEnvironmentState state = readFields();
    if (state.Name.isEmpty() == true)
    {
        ShowStatus(QStringLiteral("Name the state before saving it."));
        return;
    }
    // Refuse a state that could not be shown, in this panel where its fields are.
    WorldEnvironmentSession session;
    QString error;
    if (session.TryOpen(mWorld, state, error) == false)
    {
        ShowStatus(error);
        return;
    }
    WorldEnvironmentComparison comparison = mComparison;
    comparison.States[mSlot] = state;
    comparison.HasState[mSlot] = true;
    ShowStatus({});
    // The saved tick becomes the preview's reset point, so a preview of this slot starts there again.
    const bool shouldReopen = mSession.IsOpen() == true && mPreviewSlot == mSlot;
    const usize slot = mSlot;
    Q_EMIT ComparisonChanged(comparison, "Save Comparison State");
    if (shouldReopen == true && mComparison.HasState[slot] == true)
    {
        openSlot(slot);
    }
}

void WorldEnvironmentComparisonPanel::removeState()
{
    WorldEnvironmentComparison comparison = mComparison;
    comparison.States[mSlot] = {};
    comparison.HasState[mSlot] = false;
    Q_EMIT ComparisonChanged(comparison, "Delete Comparison State");
}

void WorldEnvironmentComparisonPanel::addRoutePoint()
{
    PreviewStartView view;
    if (mPreview.isNull() == true || mPreview->TryDescribeStartView(view) == false)
    {
        ShowStatus(QStringLiteral("The current view cannot join the route. Switch the viewport to a perspective view, "
                                  "then try again."));
        return;
    }
    if (mComparison.Route.size() >= MAX_ENVIRONMENT_ROUTE_POINTS)
    {
        ShowStatus(QStringLiteral("A route holds at most %1 viewpoints. Clear it to plan another.")
                       .arg(MAX_ENVIRONMENT_ROUTE_POINTS));
        return;
    }
    WorldEnvironmentComparison comparison = mComparison;
    comparison.Route.append(view);
    ShowStatus({});
    Q_EMIT ComparisonChanged(comparison, "Add Comparison Viewpoint");
}

void WorldEnvironmentComparisonPanel::openSlot(usize slot)
{
    QString error;
    const bool canOpen = mPreview.isNull() == false && mComparison.HasState[slot] == true;
    setPlaying(false);
    if (canOpen == true && mSession.TryOpen(mWorld, mComparison.States[slot], error) == true)
    {
        mPreviewSlot = slot;
        ShowStatus({});
        presentSession();
    }
    else if (error.isEmpty() == false)
    {
        ShowStatus(error);
    }
    refresh();
}

void WorldEnvironmentComparisonPanel::presentSession()
{
    if (mSession.IsOpen() == false || mPreview.isNull() == true)
    {
        return;
    }
    const bool isOnRoute = mFollowRoute->isChecked() == true && mComparison.Route.isEmpty() == false;
    const PreviewStartView view =
        isOnRoute == true ? EvaluateEnvironmentRoute(mComparison.Route, mRouteDistance) : mSession.GetState().Camera;
    static_cast<void>(mPreview->HoldView(view));
    mPreview->SetEnvironmentPreview(mSession.MakeEnvironment());
}

void WorldEnvironmentComparisonPanel::setPlaying(bool isPlaying)
{
    if (isPlaying == true && mSession.IsOpen() == true)
    {
        mTickRemainder = 0;
        mElapsed.start();
        mClock.start();
    }
    else
    {
        mClock.stop();
    }
    mPlay->setText(mClock.isActive() == true ? QStringLiteral("Pause") : QStringLiteral("Play"));
}

void WorldEnvironmentComparisonPanel::advanceClock()
{
    const int64 milliseconds = math::Min(static_cast<int64>(mElapsed.restart()), MAX_CLOCK_STEP_MILLISECONDS);
    mTickRemainder += milliseconds * TICKS_PER_SECOND;
    const int64 ticks = mTickRemainder / MILLISECONDS_PER_SECOND;
    mTickRemainder -= ticks * MILLISECONDS_PER_SECOND;
    mSession.Advance(static_cast<uint32>(ticks));
    if (mSession.GetTick() >= weather::MAX_WEATHER_START_TICK)
    {
        setPlaying(false);
    }
    if (mWalk->isChecked() == true && mFollowRoute->isChecked() == true && mComparison.Route.isEmpty() == false)
    {
        const float64 length = MeasureEnvironmentRoute(mComparison.Route);
        const float64 seconds = static_cast<float64>(milliseconds) / static_cast<float64>(MILLISECONDS_PER_SECOND);
        mRouteDistance = math::Min(mRouteDistance + seconds * WALK_METRES_PER_SECOND, length);
        const QSignalBlocker blocker(mRoutePosition);
        mRoutePosition->setValue(length > 0 ? static_cast<int>(mRouteDistance / length * ROUTE_SLIDER_STEPS) : 0);
    }
    presentSession();
    refreshReadout();
}

void WorldEnvironmentComparisonPanel::jumpTo(uint64 tick)
{
    QString error;
    if (mSession.IsOpen() == false)
    {
        return;
    }
    ShowStatus(mSession.TryJumpTo(tick, error) == true ? QString() : error);
    presentSession();
    refreshReadout();
}

void WorldEnvironmentComparisonPanel::refresh()
{
    const bool hasView = mPreview.isNull() == false;
    const bool isOpen = mSession.IsOpen();
    const usize other = 1 - mSlot;
    for (usize i = 0; i < ENVIRONMENT_COMPARISON_STATE_COUNT; ++i)
    {
        mSlotButtons[i]->setChecked(i == mSlot);
        mShowButtons[i]->setChecked(isOpen == true && i == mPreviewSlot);
        mShowButtons[i]->setEnabled(mCanAuthor == true && hasView == true && mComparison.HasState[i] == true);
        mShowButtons[i]->setToolTip(mComparison.HasState[i] == true ? mComparison.States[i].Name
                                                                    : QStringLiteral("Save this state first."));
    }
    mSave->setEnabled(mCanAuthor);
    mUseView->setEnabled(mCanAuthor == true && hasView == true);
    mUseOtherCamera->setEnabled(mCanAuthor == true && mComparison.HasState[other] == true);
    mRemove->setEnabled(mCanAuthor == true && mComparison.HasState[mSlot] == true);
    const bool hasClimate = mWorld.contains(WORLD_CLIMATE);
    mPreset->setEnabled(hasClimate);
    mRegion->setEnabled(hasClimate);
    mCameraText->setText(mHasFieldCamera == false ? QStringLiteral("The current view is saved with the state.")
                         : mComparison.HasState[other] == true &&
                                 AreViewsEqual(mFieldCamera, mComparison.States[other].Camera) == false
                             ? QStringLiteral("%1. State %2 has another camera, so landmarks will not line up.")
                                   .arg(FormatPosition(mFieldCamera.EyeWorld), GetSlotLetter(other))
                             : FormatPosition(mFieldCamera.EyeWorld));
    for (QWidget* control : {static_cast<QWidget*>(mLeave),
                             static_cast<QWidget*>(mPlay),
                             static_cast<QWidget*>(mStep),
                             static_cast<QWidget*>(mStepTicks),
                             static_cast<QWidget*>(mJumpTick),
                             static_cast<QWidget*>(mJump),
                             static_cast<QWidget*>(mReset)})
    {
        control->setEnabled(isOpen);
    }
    const bool hasRoute = mComparison.Route.isEmpty() == false;
    mAddPoint->setEnabled(mCanAuthor == true && hasView == true);
    mClearRoute->setEnabled(mCanAuthor == true && hasRoute == true);
    mFollowRoute->setEnabled(hasRoute);
    mRoutePosition->setEnabled(hasRoute == true && mFollowRoute->isChecked() == true);
    mWalk->setEnabled(hasRoute == true && mFollowRoute->isChecked() == true);
    mRouteText->setText(hasRoute == false
                            ? QStringLiteral("Add viewpoints to walk past the same landmarks in both states.")
                            : QStringLiteral("%1 viewpoints, %2 m. Both states use this route.")
                                  .arg(mComparison.Route.size())
                                  .arg(MeasureEnvironmentRoute(mComparison.Route), 0, 'f', POSITION_DECIMALS));
    weather::WeatherStart start;
    QString error;
    static_cast<void>(TryReadWorldWeatherStart(mWorld.value(WORLD_WEATHER_START), start, error));
    const QJsonObject climate = mWorld.value(WORLD_CLIMATE).toObject();
    const QString startWeather =
        start.HeldPresetId == 0 ? QStringLiteral("the schedule")
                                : QStringLiteral("%1 in %2")
                                      .arg(FindRecordName(climate.value("presets"_L1).toArray(), start.HeldPresetId),
                                           start.RegionId == weather::DEFAULT_WEATHER_REGION_ID
                                               ? QStringLiteral("the whole World")
                                               : FindRecordName(climate.value("regions"_L1).toArray(), start.RegionId));
    mStartText->setText(hasClimate == false
                            ? QStringLiteral("Play starts at the World's date and time. The World has no climate.")
                            : QStringLiteral("Play starts at %1 with %2.").arg(FormatTick(start.Tick), startWeather));
    mClearStart->setEnabled(mCanAuthor == true && mWorld.contains(WORLD_WEATHER_START) == true);
    refreshReadout();
}

void WorldEnvironmentComparisonPanel::refreshReadout()
{
    const bool isOpen = mSession.IsOpen();
    const bool isCompatible = mSession.GetClimateProblem().isEmpty();
    mUseAsStart->setEnabled(mCanAuthor == true && isOpen == true && isCompatible == true);
    mUseAsStart->setToolTip(isCompatible == true
                                ? QStringLiteral("Play starts at the previewed tick, weather, date and time. One Undo "
                                                 "restores the earlier start.")
                                : mSession.GetClimateProblem());
    if (isOpen == false)
    {
        mReadout->setText(QStringLiteral("Show a saved state to preview it. The World and Play stay unchanged."));
        mChannels->setRowCount(0);
        mChannels->hide();
        return;
    }
    QString text = QStringLiteral("%1: %2, %3. The camera is held; Leave Preview returns to your view.")
                       .arg(mSession.GetState().Name,
                            WorldEarthTimeField::FormatDaysSinceEpoch(mSession.GetUtcDays()),
                            FormatTick(mSession.GetTick()));
    if (isCompatible == false)
    {
        text += u'\n' + mSession.GetClimateProblem();
    }
    mWasProjectGraphShown = mPreview.isNull() == false && mPreview->IsProjectGraphShown() == true;
    if (mWasProjectGraphShown == false)
    {
        text +=
            QStringLiteral("\nThe selected built-in view draws the World's saved light. Choose the project's render "
                           "graph in the viewport to see this environment.");
    }
    mReadout->setText(text);
    refreshChannels();
}

void WorldEnvironmentComparisonPanel::refreshChannels()
{
    if (mPreview.isNull() == true)
    {
        return;
    }
    const QList<EnvironmentChannel> channels = mSession.DescribeChannels(mPreview->Scene());
    mChannels->setRowCount(static_cast<int>(channels.size()));
    for (qsizetype row = 0; row < channels.size(); ++row)
    {
        const EnvironmentChannel& channel = channels[row];
        // The built-in views draw the World's saved light, so they show none of the preview.
        const bool isHiddenByView =
            channel.Support == EnvironmentChannelSupport::Shown && mWasProjectGraphShown == false;
        const QString supportText = isHiddenByView == true ? QStringLiteral("Not in this view. Choose the project's "
                                                                            "render graph")
                                                           : GetSupportText(channel.Support);
        const QString support =
            channel.Detail.isEmpty() == true ? supportText : supportText + QStringLiteral(". ") + channel.Detail;
        const QString name =
            channel.Value.isEmpty() == true ? channel.Name : QStringLiteral("%1\n%2").arg(channel.Name, channel.Value);
        const foundation::StaticArray<QString, CHANNEL_COLUMN_COUNT> texts{name, support};
        for (int column = 0; column < mChannels->columnCount(); ++column)
        {
            QTableWidgetItem* itemOrNull = mChannels->item(static_cast<int>(row), column);
            if (itemOrNull == nullptr)
            {
                itemOrNull = new QTableWidgetItem;
                mChannels->setItem(static_cast<int>(row), column, itemOrNull);
            }
            itemOrNull->setText(texts[static_cast<usize>(column)]);
            itemOrNull->setToolTip(texts[static_cast<usize>(column)]);
        }
    }
    mChannels->show();
    fitChannelTable();
}

void WorldEnvironmentComparisonPanel::fitChannelTable()
{
    mChannels->setFixedHeight(mChannels->horizontalHeader()->sizeHint().height() +
                              mChannels->verticalHeader()->length() + 2 * mChannels->frameWidth());
}
} // namespace ludus::editor
