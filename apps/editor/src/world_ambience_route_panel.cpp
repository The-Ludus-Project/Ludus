#include "internal/world_ambience_route_panel.h"

#include "design_tokens.h"
#include "internal/world_ambience_route_plot.h"
#if defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
#    include "internal/world_ambience_audition.h"
#endif

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStringList>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <new>

namespace ludus::editor
{
#if !defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
/// Listen needs the player's audio adapter, which this platform does not build.
class WorldAmbienceAudition final
{
};
#endif

namespace
{
using namespace foundation;
namespace zones_format = content::ambience;
namespace ambience = gameplay::ambience;

constexpr int32 TICKS_PER_SECOND = static_cast<int32>(content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND);
/// Time between two steps of a walk in the dialog.
constexpr int32 WALK_INTERVAL_MILLISECONDS = 50;
constexpr int32 MILLISECONDS_PER_SECOND = 1000;
constexpr int32 WALK_TICKS = TICKS_PER_SECOND * WALK_INTERVAL_MILLISECONDS / MILLISECONDS_PER_SECOND;
/// Quiet time after an edit before the route is walked again.
constexpr int32 REFRESH_DELAY_MILLISECONDS = 150;
constexpr int32 ROUTE_LINES = 4;
constexpr int32 TABLE_ROWS = 5;
constexpr float64 MAXIMUM_SPEED = 100;
constexpr float64 MINIMUM_SPEED = 0.1;
constexpr float64 HOUR_STEP = 0.5;
constexpr int32 FORWARD_INDEX = 0;
constexpr float64 PERCENT = 100;
constexpr qsizetype COORDINATE_COUNT = 3;

[[nodiscard]] QString FormatPercent(float64 value)
{
    return QStringLiteral("%1%").arg(value * PERCENT, 0, 'f', 0);
}

[[nodiscard]] QString FormatMetres(float64 metres)
{
    return QStringLiteral("%1 m").arg(metres, 0, 'f', 1);
}

/// Middle of a zone: of its box, or the fully covered sample nearest to the middle of its coverage.
[[nodiscard]] bool TryGetZoneCentre(const zones_format::AmbienceZone& zone, math::Vector3d& outCentreWorld)
{
    if (zone.Shape == zones_format::AmbienceShapeKind::Box)
    {
        outCentreWorld = (zone.Box.MinimumWorld + zone.Box.MaximumWorld) * 0.5;
        return true;
    }
    const zones_format::AmbienceGrid& grid = zone.Grid;
    float64 total = 0;
    float64 sumX = 0;
    float64 sumZ = 0;
    uint8 peak = 0;
    for (usize i = 0; i < grid.Coverage.GetSize(); ++i)
    {
        const float64 weight = grid.Coverage[i];
        total += weight;
        const usize row = i / grid.Columns;
        sumX += weight * static_cast<float64>(i % grid.Columns);
        sumZ += weight * static_cast<float64>(row);
        peak = math::Max(peak, grid.Coverage[i]);
    }
    if (total <= 0)
    {
        return false;
    }
    // The middle of a ring or a crescent is outside it, so stand on its strongest sample nearest to that middle.
    float64 nearest = -1;
    for (usize i = 0; i < grid.Coverage.GetSize(); ++i)
    {
        const float64 column = static_cast<float64>(i % grid.Columns);
        const usize rowIndex = i / grid.Columns;
        const float64 row = static_cast<float64>(rowIndex);
        const float64 distance =
            ((column - (sumX / total)) * (column - (sumX / total))) + ((row - (sumZ / total)) * (row - (sumZ / total)));
        if (grid.Coverage[i] == peak && (nearest < 0 || distance < nearest))
        {
            nearest = distance;
            outCentreWorld = {grid.OriginXWorld + (column * grid.SpacingXMetres),
                              0,
                              grid.OriginZWorld + (row * grid.SpacingZMetres)};
        }
    }
    return true;
}

[[nodiscard]] QDoubleSpinBox*
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object name, then the spoken label.
MakeSpin(const QString& name, const QString& label, float64 maximum, const QString& unit, QWidget* parentOrNull)
{
    QDoubleSpinBox* spin = new QDoubleSpinBox(parentOrNull);
    spin->setObjectName(name);
    spin->setAccessibleName(label);
    spin->setRange(0, maximum);
    spin->setDecimals(1);
    spin->setSuffix(unit);
    return spin;
}

[[nodiscard]] QTreeWidget*
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object name, then the spoken label.
MakeTable(const QString& name, const QString& label, const QStringList& headers, QWidget* parentOrNull)
{
    QTreeWidget* table = new QTreeWidget(parentOrNull);
    table->setObjectName(name);
    table->setAccessibleName(label);
    table->setHeaderLabels(headers);
    table->setRootIsDecorated(false);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->setMinimumHeight(design::SIZE_ROW * TABLE_ROWS);
    return table;
}

[[nodiscard]] QString DescribeRouteProblem(ambience::AmbienceRouteStatus status)
{
    switch (status)
    {
        case ambience::AmbienceRouteStatus::InvalidRoute:
            return QStringLiteral("A route needs 2 to %1 points that are not all in one place. Edit the route or press "
                                  "Through Zones.")
                .arg(ambience::MAX_AMBIENCE_ROUTE_POINTS);
        case ambience::AmbienceRouteStatus::TooLong:
            return QStringLiteral("The route is too long for this speed. Shorten it or raise the speed.");
        case ambience::AmbienceRouteStatus::AllocationFailed:
            return QStringLiteral("Not enough memory to walk the route. Close other documents and try again.");
        case ambience::AmbienceRouteStatus::InvalidOptions:
            return QStringLiteral("Set a speed greater than zero.");
        case ambience::AmbienceRouteStatus::InvalidZones:
            return QStringLiteral("Repair the zone problems to walk the route.");
        case ambience::AmbienceRouteStatus::Success:
            break;
    }
    return {};
}
} // namespace

bool TryReadAmbienceRoute(const QString& text, Array<math::Vector3d>& outPointsWorld, QString& outError)
{
    Array<math::Vector3d> points;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (qsizetype i = 0; i < lines.size(); ++i)
    {
        if (lines[i].trimmed().isEmpty() == true)
        {
            continue;
        }
        const QStringList parts = lines[i].split(QLatin1Char(','));
        bool isNumber[COORDINATE_COUNT] = {};
        float64 values[COORDINATE_COUNT] = {};
        for (qsizetype axis = 0; axis < COORDINATE_COUNT && axis < parts.size(); ++axis)
        {
            values[axis] = parts[axis].trimmed().toDouble(&isNumber[axis]);
        }
        if (parts.size() != COORDINATE_COUNT || isNumber[0] == false || isNumber[1] == false || isNumber[2] == false)
        {
            outError = QStringLiteral("Route line %1 is not a point. Write x, y, z in metres, such as 12, 1.7, -4.")
                           .arg(i + 1);
            return false;
        }
        if (points.TryAdd({values[0], values[1], values[2]}) == false)
        {
            outError = DescribeRouteProblem(ambience::AmbienceRouteStatus::AllocationFailed);
            return false;
        }
    }
    outPointsWorld = Move(points);
    return true;
}

QString MakeAmbienceRoute(const zones_format::AmbienceZones& zones)
{
    QStringList lines;
    for (const zones_format::AmbienceZone& zone : zones.Zones)
    {
        math::Vector3d centreWorld{};
        if (zone.IsHeard() == true && TryGetZoneCentre(zone, centreWorld) == true)
        {
            lines.append(QStringLiteral("%1, %2, %3")
                             .arg(centreWorld.X, 0, 'f', 1)
                             .arg(centreWorld.Y, 0, 'f', 1)
                             .arg(centreWorld.Z, 0, 'f', 1));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

WorldAmbienceRoutePanel::WorldAmbienceRoutePanel(const QString& contentDirectory, QWidget* parentOrNull)
    : QWidget(parentOrNull), mContentDirectory(contentDirectory)
{
    setObjectName(QStringLiteral("worldAmbienceRoutePanel"));
    mRefreshTimer.setSingleShot(true);
    mRefreshTimer.setInterval(REFRESH_DELAY_MILLISECONDS);
    mWalkTimer.setTimerType(Qt::PreciseTimer);
    mWalkTimer.setInterval(WALK_INTERVAL_MILLISECONDS);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    buildFields();
    buildResults();
    connect(&mRefreshTimer, &QTimer::timeout, this, &WorldAmbienceRoutePanel::walkRoute);
    connect(&mWalkTimer, &QTimer::timeout, this, &WorldAmbienceRoutePanel::advance);
}

WorldAmbienceRoutePanel::~WorldAmbienceRoutePanel() = default;

void WorldAmbienceRoutePanel::buildFields()
{
    QVBoxLayout* layout = static_cast<QVBoxLayout*>(this->layout());
    QHBoxLayout* heading = new QHBoxLayout();
    QLabel* label = new QLabel(QStringLiteral("&Route points: x, y, z in metres, one per line"), this);
    QPushButton* throughZones = new QPushButton(QStringLiteral("Through Zones"), this);
    throughZones->setObjectName(QStringLiteral("worldAmbienceThroughZones"));
    throughZones->setToolTip(QStringLiteral("Route through the middle of every zone that is heard"));
    throughZones->setAutoDefault(false);
    heading->addWidget(label, 1);
    heading->addWidget(throughZones);
    layout->addLayout(heading);
    mRouteOrNull = new QPlainTextEdit(this);
    mRouteOrNull->setObjectName(QStringLiteral("worldAmbienceRoute"));
    mRouteOrNull->setAccessibleName(QStringLiteral("Route points"));
    mRouteOrNull->setTabChangesFocus(true);
    mRouteOrNull->setMaximumHeight(fontMetrics().lineSpacing() * (ROUTE_LINES + 1));
    label->setBuddy(mRouteOrNull);
    layout->addWidget(mRouteOrNull);

    QFormLayout* conditions = new QFormLayout();
    mSpeedOrNull = MakeSpin(QStringLiteral("worldAmbienceSpeed"),
                            QStringLiteral("Walking speed"),
                            MAXIMUM_SPEED,
                            QStringLiteral(" m/s"),
                            this);
    mSpeedOrNull->setMinimum(MINIMUM_SPEED);
    mSpeedOrNull->setValue(ambience::DEFAULT_AMBIENCE_ROUTE_SPEED);
    mHourOrNull = MakeSpin(QStringLiteral("worldAmbienceHour"),
                           QStringLiteral("Local solar hour"),
                           zones_format::AMBIENCE_HOURS_PER_DAY,
                           QStringLiteral(" h"),
                           this);
    mHourOrNull->setSingleStep(HOUR_STEP);
    mHourOrNull->setValue(zones_format::DEFAULT_AMBIENCE_SOLAR_HOUR);
    mPrecipitationOrNull = MakeSpin(QStringLiteral("worldAmbienceRain"),
                                    QStringLiteral("Rain and snow"),
                                    zones_format::MAX_AMBIENCE_PRECIPITATION,
                                    QStringLiteral(" mm/h"),
                                    this);
    mWindOrNull = MakeSpin(QStringLiteral("worldAmbienceWind"),
                           QStringLiteral("Wind"),
                           zones_format::MAX_AMBIENCE_WIND_SPEED,
                           QStringLiteral(" m/s"),
                           this);
    QHBoxLayout* first = new QHBoxLayout();
    first->addWidget(mSpeedOrNull);
    first->addWidget(new QLabel(QStringLiteral("Hour"), this));
    first->addWidget(mHourOrNull);
    conditions->addRow(QStringLiteral("Speed"), first);
    QHBoxLayout* second = new QHBoxLayout();
    second->addWidget(mPrecipitationOrNull);
    second->addWidget(new QLabel(QStringLiteral("Wind"), this));
    second->addWidget(mWindOrNull);
    conditions->addRow(QStringLiteral("Rain"), second);
    layout->addLayout(conditions);

    connect(throughZones, &QPushButton::clicked, this, [this]() { SetRoute(MakeAmbienceRoute(mZones)); });
    const auto refreshLater = [this]() {
        setListening(false);
        mRefreshTimer.start();
    };
    connect(mRouteOrNull, &QPlainTextEdit::textChanged, this, refreshLater);
    for (QDoubleSpinBox* spin : {mSpeedOrNull, mHourOrNull, mPrecipitationOrNull, mWindOrNull})
    {
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this]() { mRefreshTimer.start(); });
    }
}

void WorldAmbienceRoutePanel::buildResults()
{
    QVBoxLayout* layout = static_cast<QVBoxLayout*>(this->layout());
    QHBoxLayout* controls = new QHBoxLayout();
    mDirectionOrNull = new QComboBox(this);
    mDirectionOrNull->setObjectName(QStringLiteral("worldAmbienceDirection"));
    mDirectionOrNull->setAccessibleName(QStringLiteral("Walking direction"));
    mDirectionOrNull->addItems({QStringLiteral("Forward"), QStringLiteral("Back")});
    mWalkOrNull = new QPushButton(QStringLiteral("Walk"), this);
    mWalkOrNull->setObjectName(QStringLiteral("worldAmbienceWalk"));
    mWalkOrNull->setToolTip(QStringLiteral("Walk the route forward and back"));
    mListenOrNull = new QPushButton(QStringLiteral("Listen"), this);
    mListenOrNull->setObjectName(QStringLiteral("worldAmbienceListen"));
    mListenOrNull->setToolTip(QStringLiteral("Play the zones at the listener"));
#if !defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
    mListenOrNull->hide();
#endif
    for (QPushButton* button : {mWalkOrNull, mListenOrNull})
    {
        button->setCheckable(true);
        button->setAutoDefault(false);
    }
    controls->addWidget(mDirectionOrNull);
    controls->addWidget(mWalkOrNull);
    controls->addWidget(mListenOrNull);
    controls->addStretch(1);
    layout->addLayout(controls);

    mPlotOrNull = new WorldAmbienceRoutePlot(this);
    layout->addWidget(mPlotOrNull, 1);
    mListenerOrNull = new QSlider(Qt::Horizontal, this);
    mListenerOrNull->setObjectName(QStringLiteral("worldAmbienceListener"));
    mListenerOrNull->setAccessibleName(QStringLiteral("Listener along the route"));
    layout->addWidget(mListenerOrNull);
    mListenerTextOrNull = new QLabel(this);
    mListenerTextOrNull->setObjectName(QStringLiteral("worldAmbienceListenerText"));
    mListenerTextOrNull->setWordWrap(true);
    layout->addWidget(mListenerTextOrNull);
    mContributionsOrNull = MakeTable(QStringLiteral("worldAmbienceContributions"),
                                     QStringLiteral("What the listener hears"),
                                     {QStringLiteral("Zone"),
                                      QStringLiteral("Cue"),
                                      QStringLiteral("Coverage"),
                                      QStringLiteral("Time"),
                                      QStringLiteral("Weather"),
                                      QStringLiteral("Share"),
                                      QStringLiteral("Cue gain")},
                                     this);
    layout->addWidget(mContributionsOrNull);
    mTransitionsOrNull = MakeTable(QStringLiteral("worldAmbienceTransitions"),
                                   QStringLiteral("Transitions along the route"),
                                   {QStringLiteral("Direction"),
                                    QStringLiteral("From"),
                                    QStringLiteral("To"),
                                    QStringLiteral("At"),
                                    QStringLiteral("Length")},
                                   this);
    layout->addWidget(mTransitionsOrNull);
    mStatusOrNull = new QLabel(this);
    mStatusOrNull->setObjectName(QStringLiteral("worldAmbienceRouteStatus"));
    mStatusOrNull->setWordWrap(true);
    mStatusOrNull->setTextFormat(Qt::PlainText);
    layout->addWidget(mStatusOrNull);

    connect(mDirectionOrNull, &QComboBox::currentIndexChanged, this, [this]() {
        mPlotOrNull->SetLeg(&mTrace, &getLeg());
        showListener();
    });
    connect(mListenerOrNull, &QSlider::valueChanged, this, &WorldAmbienceRoutePanel::showListener);
    connect(mPlotOrNull, &WorldAmbienceRoutePlot::ListenerRequested, this, &WorldAmbienceRoutePanel::SetListenerMetres);
    connect(mWalkOrNull, &QPushButton::toggled, this, &WorldAmbienceRoutePanel::setWalking);
    connect(mListenOrNull, &QPushButton::toggled, this, &WorldAmbienceRoutePanel::setListening);
}

void WorldAmbienceRoutePanel::SetZones(const zones_format::AmbienceZones& zones)
{
    setListening(false);
    if (zones_format::TryCopyAmbienceZones(zones, mZones) != zones_format::AmbienceStatus::Success)
    {
        mStatusOrNull->setText(DescribeRouteProblem(ambience::AmbienceRouteStatus::AllocationFailed));
        return;
    }
    mRefreshTimer.start();
}

void WorldAmbienceRoutePanel::SetSolarHour(float64 hour)
{
    mHourOrNull->setValue(hour);
}

QString WorldAmbienceRoutePanel::GetRoute() const
{
    return mRouteOrNull->toPlainText();
}

void WorldAmbienceRoutePanel::SetRoute(const QString& route)
{
    mRouteOrNull->setPlainText(route);
    walkRoute();
}

const ambience::AmbienceRouteTrace& WorldAmbienceRoutePanel::GetTrace() const noexcept
{
    return mTrace;
}

const ambience::AmbienceRouteLeg& WorldAmbienceRoutePanel::getLeg() const
{
    return mDirectionOrNull->currentIndex() == FORWARD_INDEX ? mTrace.Forward : mTrace.Reverse;
}

zones_format::AmbienceConditions WorldAmbienceRoutePanel::getConditions() const
{
    return
    {
        .SolarHour = mHourOrNull->value(),
        .Precipitation = mPrecipitationOrNull->value(),
        .WindSpeed = mWindOrNull->value(),
    };
}

QString WorldAmbienceRoutePanel::getCueName(uint32 cue) const
{
    return cue < mTrace.Cues.GetSize() ? QString::fromUtf8(mTrace.Cues[cue].View()) : QStringLiteral("Silence");
}

void WorldAmbienceRoutePanel::walkRoute()
{
    mRefreshTimer.stop();
    // The plot borrows the trace.
    mPlotOrNull->SetLeg(nullptr, nullptr);
    mTrace = {};
    QString problem;
    Array<math::Vector3d> pointsWorld;
    if (mZones.Zones.IsEmpty() == true)
    {
        problem = QStringLiteral("Generate or add zones to walk through them.");
    }
    else if (TryReadAmbienceRoute(mRouteOrNull->toPlainText(), pointsWorld, problem) == true)
    {
        const ambience::AmbienceRouteOptions options
        {
            .SpeedMetresPerSecond = mSpeedOrNull->value(),
            .Conditions = getConditions(),
        };
        problem = DescribeRouteProblem(ambience::TryTraceAmbienceRoute(mZones, pointsWorld.AsView(), options, mTrace));
    }
    const bool hasTrace = mTrace.Forward.Samples.IsEmpty() == false;
    const bool isConfigured =
        hasTrace == true &&
        mInspector.TryConfigure(mZones, ambience::MAX_AMBIENCE_ZONE_VOICES, static_cast<uint32>(TICKS_PER_SECOND));
    {
        const QSignalBlocker blocker(mListenerOrNull);
        mListenerOrNull->setRange(0, hasTrace == true ? static_cast<int32>(mTrace.Forward.Samples.GetSize()) - 1 : 0);
    }
    mListenerOrNull->setEnabled(hasTrace);
    mWalkOrNull->setEnabled(hasTrace);
    mListenOrNull->setEnabled(isConfigured);
    if (hasTrace == true)
    {
        mPlotOrNull->SetLeg(&mTrace, &getLeg());
        problem =
            QStringLiteral("%1 long, at most %2 of %3 voices. Forward and back differ by at most %4 of full gain.")
                .arg(FormatMetres(mTrace.LengthMetres))
                .arg(mTrace.MaximumVoices)
                .arg(ambience::MAX_AMBIENCE_ZONE_VOICES)
                .arg(FormatPercent(mTrace.MaximumDirectionDifference));
        uint32 deniedCue = ambience::AMBIENCE_NO_CUE;
        for (const ambience::AmbienceEvent& event : mTrace.Forward.Events)
        {
            deniedCue = event.Kind == ambience::AmbienceEventKind::Deny ? event.Cue : deniedCue;
        }
        if (deniedCue != ambience::AMBIENCE_NO_CUE)
        {
            problem += QStringLiteral(" %1 waits for a voice. Lower the priority or gain of a zone it overlaps, or "
                                      "share a cue between zones.")
                           .arg(getCueName(deniedCue));
        }
    }
    else
    {
        setWalking(false);
    }
    mStatusOrNull->setText(problem);
    showTransitions();
    showListener();
}

void WorldAmbienceRoutePanel::showTransitions()
{
    mTransitionsOrNull->clear();
    const auto addLeg = [this](const ambience::AmbienceRouteLeg& leg, const QString& direction) {
        for (const ambience::AmbienceTransition& transition : leg.Transitions)
        {
            new QTreeWidgetItem(mTransitionsOrNull,
                                QStringList{direction,
                                            getCueName(transition.FromCue),
                                            getCueName(transition.ToCue),
                                            FormatMetres(transition.CrossoverMetres),
                                            FormatMetres(transition.GetLengthMetres())});
        }
    };
    addLeg(mTrace.Forward, QStringLiteral("Forward"));
    addLeg(mTrace.Reverse, QStringLiteral("Back"));
}

void WorldAmbienceRoutePanel::SetListenerMetres(float64 metres)
{
    const Array<ambience::AmbienceRouteSample>& samples = getLeg().Samples;
    usize nearest = 0;
    for (usize i = 1; i < samples.GetSize(); ++i)
    {
        if (math::Abs(samples[i].DistanceMetres - metres) < math::Abs(samples[nearest].DistanceMetres - metres))
        {
            nearest = i;
        }
    }
    mListenerOrNull->setValue(static_cast<int32>(nearest));
}

void WorldAmbienceRoutePanel::showListener()
{
    mContributionsOrNull->clear();
    const ambience::AmbienceRouteLeg& leg = getLeg();
    const usize index = static_cast<usize>(mListenerOrNull->value());
    if (index >= leg.Samples.GetSize())
    {
        mListenerTextOrNull->clear();
        return;
    }
    const ambience::AmbienceRouteSample& sample = leg.Samples[index];
    mPlotOrNull->SetListenerMetres(sample.DistanceMetres);
    mListenerTextOrNull->setText(QStringLiteral("Listener at %1 of the route (%2, %3, %4), %5 voices, loudest: %6")
                                     .arg(FormatMetres(sample.DistanceMetres))
                                     .arg(sample.PositionWorld.X, 0, 'f', 1)
                                     .arg(sample.PositionWorld.Y, 0, 'f', 1)
                                     .arg(sample.PositionWorld.Z, 0, 'f', 1)
                                     .arg(sample.VoiceCount)
                                     .arg(getCueName(sample.DominantCue)));
    // Coverage and shares do not depend on the walk so far. The gain does, so it comes from the walk itself.
    mInspector.Advance({ .PositionWorld = sample.PositionWorld, .Conditions = getConditions() });
    mInspector.ClearEvents();
    const BorrowedView<const float64> gains = ambience::GetAmbienceRouteGains(mTrace, leg, index);
    for (const ambience::AmbienceZoneMix& mix : mInspector.GetZones())
    {
        if (mix.Coverage <= 0)
        {
            continue;
        }
        const bool hasCue = mix.Cue != ambience::AMBIENCE_NO_CUE;
        new QTreeWidgetItem(mContributionsOrNull,
                            QStringList{QString::fromUtf8(mZones.Zones[mix.Zone].Name.GetView()),
                                        getCueName(mix.Cue),
                                        FormatPercent(mix.Coverage),
                                        FormatPercent(mix.HourLevel),
                                        FormatPercent(mix.WeatherLevel),
                                        FormatPercent(mix.Share),
                                        hasCue == true ? FormatPercent(gains[mix.Cue]) : QStringLiteral("—")});
    }
}

void WorldAmbienceRoutePanel::setWalking(bool isWalking)
{
    const QSignalBlocker blocker(mWalkOrNull);
    mWalkOrNull->setChecked(isWalking);
    if (isWalking == true || mListenOrNull->isChecked() == true)
    {
        mWalkTimer.start();
    }
    else
    {
        mWalkTimer.stop();
    }
}

void WorldAmbienceRoutePanel::setListening(bool isListening)
{
#if defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
    bool isPlaying = false;
    if (isListening == true)
    {
        QString error;
        if (mAudition.Get() == nullptr)
        {
            mAudition.Reset(new (std::nothrow) WorldAmbienceAudition());
        }
        isPlaying = mAudition.Get() != nullptr &&
                    mAudition->Start(mZones, mContentDirectory, audio::Mode::Device, error) == true;
        if (isPlaying == false)
        {
            mStatusOrNull->setText(error);
        }
    }
    else
    {
        mAudition.Reset();
    }
    {
        const QSignalBlocker blocker(mListenOrNull);
        mListenOrNull->setChecked(isPlaying);
    }
    setWalking(mWalkOrNull->isChecked());
#else
    static_cast<void>(isListening);
#endif
}

void WorldAmbienceRoutePanel::advance()
{
    if (mWalkOrNull->isChecked() == true)
    {
        const int32 next = mListenerOrNull->value() + WALK_TICKS;
        if (next <= mListenerOrNull->maximum())
        {
            mListenerOrNull->setValue(next);
        }
        else if (mDirectionOrNull->currentIndex() == FORWARD_INDEX)
        {
            // Turn around at the end, and stop back at the start.
            const QSignalBlocker blocker(mListenerOrNull);
            mListenerOrNull->setValue(0);
            mDirectionOrNull->setCurrentIndex(FORWARD_INDEX + 1);
        }
        else
        {
            {
                const QSignalBlocker blocker(mListenerOrNull);
                mListenerOrNull->setValue(0);
            }
            mDirectionOrNull->setCurrentIndex(FORWARD_INDEX);
            setWalking(false);
        }
    }
#if defined(LUDUS_EDITOR_AMBIENCE_AUDITION)
    const Array<ambience::AmbienceRouteSample>& samples = getLeg().Samples;
    const usize index = static_cast<usize>(mListenerOrNull->value());
    if (mAudition.Get() != nullptr && index < samples.GetSize())
    {
        mAudition->Service({ .PositionWorld = samples[index].PositionWorld, .Conditions = getConditions() },
                           static_cast<uint32>(WALK_TICKS));
        const QString failedCue = mAudition->GetFailedCue();
        if (failedCue.isEmpty() == false)
        {
            mStatusOrNull->setText(QStringLiteral("%1 cannot be played. Check it in Audio content: it needs a loop and "
                                                  "a stereo recording.")
                                       .arg(failedCue));
        }
    }
#endif
}
} // namespace ludus::editor
