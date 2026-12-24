#include "internal/play_sky_controls.h"

#include "internal/world_earth_time_zone.h"

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/world/celestial_transform.hpp>

#include <QComboBox>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimeZone>
#include <QTimer>

namespace ludus::editor
{
using namespace foundation;
using namespace first_person::sky_control;

namespace
{
constexpr int POLL_MILLISECONDS = 40;
constexpr int MILLISECONDS_PER_SECOND = 1000;
constexpr int SKY_SPEED_CHOICES = 7;
constexpr StaticArray<int, SKY_SPEED_CHOICES> SKY_SPEEDS{{0, 25, 50, 100, 200, 400, 800}};
constexpr int SECONDS_PER_DAY = MILLISECONDS_PER_DAY / MILLISECONDS_PER_SECOND;
} // namespace

PlaySkyControls::PlaySkyControls(QWidget* parent)
    : QWidget(parent), mPoll(new QTimer(this)), mMessage(new QLabel(this)), mSkyFields(new QWidget(this)),
      mWeatherTick(new QLabel(this)), mTime(new QDateTimeEdit(this)), mScrub(new QSlider(Qt::Horizontal, this)),
      mSpeed(new QComboBox(this)), mPause(new QPushButton(this)), mStep(new QPushButton(QStringLiteral("Step"), this)),
      mReset(new QPushButton(QStringLiteral("Reset to World"), this))
{
    setObjectName(QStringLiteral("playSkyControls"));
    QHBoxLayout* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* sky = new QHBoxLayout(mSkyFields);
    sky->setContentsMargins(0, 0, 0, 0);
    row->addWidget(mSkyFields, 1);
    mWeatherTick->setObjectName(QStringLiteral("playWeatherTick"));
    row->addWidget(mWeatherTick);
    QLabel* timeLabel = new QLabel(QStringLiteral("Time of day"), this);
    timeLabel->setBuddy(mTime);
    sky->addWidget(timeLabel);
    mTime->setObjectName(QStringLiteral("playSkyTime"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    mTime->setTimeZone(GetUtcTimeZone());
#else
    mTime->setTimeSpec(Qt::UTC);
#endif
    mTime->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'"));
    mTime->setKeyboardTracking(false);
    mTime->setToolTip(QStringLiteral("Presented Earth time in UTC. Edit the date and time or drag the slider. "
                                     "While paused, this changes the sky, lighting and shadows with gameplay frozen."));
    sky->addWidget(mTime);
    mScrub->setObjectName(QStringLiteral("playSkyScrub"));
    mScrub->setAccessibleName(QStringLiteral("Scrub time of day"));
    mScrub->setToolTip(mTime->toolTip());
    mScrub->setRange(0, SECONDS_PER_DAY - 1);
    sky->addWidget(mScrub, 1);
    QLabel* speedLabel = new QLabel(QStringLiteral("Sky speed"), this);
    speedLabel->setBuddy(mSpeed);
    sky->addWidget(speedLabel);
    mSpeed->setObjectName(QStringLiteral("playSkySpeed"));
    mSpeed->setToolTip(QStringLiteral("Session multiplier of the World's Day length. 0× holds the sky while "
                                      "gameplay continues."));
    for (const int percent : SKY_SPEEDS)
    {
        mSpeed->addItem(QString::number(static_cast<float64>(percent) / SPEED_PERCENT) + QStringLiteral("×"), percent);
    }
    sky->addWidget(mSpeed);
    mPause->setObjectName(QStringLiteral("playSkyPause"));
    mPause->setToolTip(QStringLiteral("Pause or resume movement, rules, weather and the sky clock."));
    row->addWidget(mPause);
    mStep->setObjectName(QStringLiteral("playSkyStep"));
    mStep->setToolTip(QStringLiteral("While paused, run one gameplay tick with neutral input and stay paused."));
    row->addWidget(mStep);
    mReset->setObjectName(QStringLiteral("playSkyReset"));
    mReset->setToolTip(QStringLiteral("Restore 1× and the World’s Earth time at the current gameplay tick. "
                                      "Keep the player, rules and pause state."));
    row->addWidget(mReset);
    row->addWidget(mMessage);

    connect(mPause, &QPushButton::clicked, this, [this]() {
        send(mIsPaused == true ? Command::Resume : Command::Pause);
    });
    connect(mStep, &QPushButton::clicked, this, [this]() { send(Command::Step); });
    connect(mReset, &QPushButton::clicked, this, [this]() { send(Command::Reset); });
    connect(mSpeed, &QComboBox::activated, this, [this](int index) {
        send(Command::Speed, mSpeed->itemData(index).toULongLong());
    });
    connect(mTime, &QDateTimeEdit::dateTimeChanged, this, [this]() { mHasTimeEdit = true; });
    connect(mTime, &QDateTimeEdit::editingFinished, this, [this]() {
        if (mHasTimeEdit == true)
        {
            mHasTimeEdit = false;
            scrub(mTime->dateTime().toMSecsSinceEpoch());
            mTime->clearFocus();
        }
        mPresentedText = mTime->text();
    });
    connect(mScrub, &QSlider::sliderPressed, this, [this]() { mDragDate = mPresentedDate; });
    connect(mScrub, &QSlider::sliderReleased, this, [this]() { mDragDate = {}; });
    connect(mScrub, &QSlider::valueChanged, this, [this](int seconds) {
        const QDate date = mDragDate.isValid() == true ? mDragDate : mPresentedDate;
        scrub(QDateTime(date, QTime(0, 0), GetUtcTimeZone()).toMSecsSinceEpoch() +
              static_cast<int64>(seconds) * MILLISECONDS_PER_SECOND);
    });
    mPoll->setInterval(POLL_MILLISECONDS);
    connect(mPoll, &QTimer::timeout, this, [this]() { poll(); });
    hide();
}

QString PlaySkyControls::Begin(bool hasSky, bool hasClimate)
{
    End();
    mDirectory.reset(new QTemporaryDir());
    mHasSessionControls = hasSky == true || hasClimate == true;
    mSkyFields->setVisible(hasSky);
    mReset->setVisible(hasSky);
    mWeatherTick->setVisible(hasClimate);
    mWeatherTick->clear();
    mMessage->setText(mDirectory->isValid() == true
                          ? QStringLiteral("Waiting for Play")
                          : QStringLiteral("Play controls unavailable. Check the temporary folder and restart Play."));
    if (mDirectory->isValid() == false)
    {
        return {};
    }
    if (mHasSessionControls == true)
    {
        mPoll->start();
    }
    return mDirectory->path();
}

void PlaySkyControls::End()
{
    mPoll->stop();
    mDirectory.reset();
    mHasSessionControls = false;
    mHasReportedVisible = false;
    mSent = 0;
    mAcknowledged = 0;
    mHasQueuedScrub = false;
    mHasFrame = false;
    mIsPaused = false;
    mHasTimeEdit = false;
    mPresentedText.clear();
    mDragDate = {};
    mPresentedDate = {};
    SetControllable(false);
}

void PlaySkyControls::SetControllable(bool isControllable)
{
    mIsControllable = isControllable;
    if (isControllable == true && mHasReportedVisible == false && mDirectory.isNull() == false &&
        mDirectory->isValid() == true)
    {
        QSaveFile receipt(mDirectory->filePath(QString::fromLatin1(VISIBLE_FILE)));
        mHasReportedVisible = receipt.open(QIODevice::WriteOnly) == true && receipt.commit() == true;
        if (mHasReportedVisible == false)
        {
            mMessage->setText(
                QStringLiteral("Cannot signal Play readiness. Check the temporary folder and restart Play."));
        }
    }
    setVisible(isControllable == true && mDirectory.isNull() == false &&
               (mHasSessionControls == true || mHasReportedVisible == false));
    updateControls();
}

void PlaySkyControls::updateControls()
{
    const bool canSend = mHasFrame == true && mIsControllable == true && mSent == mAcknowledged;
    mTime->setEnabled(mHasFrame);
    mScrub->setEnabled(mHasFrame);
    mPause->setText(mIsPaused == true ? QStringLiteral("Resume") : QStringLiteral("Pause"));
    mPause->setEnabled(canSend);
    mStep->setEnabled(canSend == true && mIsPaused == true);
    mReset->setEnabled(canSend);
    mSpeed->setEnabled(canSend);
}

void PlaySkyControls::send(Command command, uint64 argument)
{
    if (mDirectory.isNull() == true || mHasFrame == false || mIsControllable == false || mSent != mAcknowledged)
    {
        return;
    }
    const Bytes<COMMAND_WORDS> bytes =
        Encode(Record<COMMAND_WORDS>{{mSent + 1, static_cast<uint64>(command), argument}});
    QSaveFile file(mDirectory->filePath(QString::fromLatin1(COMMAND_FILE)));
    const qint64 size = static_cast<qint64>(bytes.GetSize());
    if (file.open(QIODevice::WriteOnly) == false ||
        file.write(reinterpret_cast<const char*>(bytes.GetData()), size) != size || file.commit() == false)
    {
        mMessage->setText(QStringLiteral("Play command could not be sent. Check the temporary folder and retry."));
        return;
    }
    ++mSent;
    mMessage->clear();
    updateControls();
}

void PlaySkyControls::scrub(int64 unixMilliseconds)
{
    const int64 utcMilliseconds = unixMilliseconds - J2000_UNIX_MILLISECONDS;
    constexpr int64 LIMIT = static_cast<int64>(gameplay::world::MAX_EARTH_CELESTIAL_DAYS * MILLISECONDS_PER_DAY);
    if (utcMilliseconds < -LIMIT || utcMilliseconds > LIMIT)
    {
        mMessage->setText(QStringLiteral("Choose a UTC date within the Earth preset’s range (1950–2050)."));
        return;
    }
    if (mSent != mAcknowledged)
    {
        mQueuedScrub = utcMilliseconds;
        mHasQueuedScrub = true;
        return;
    }
    send(Command::Scrub, static_cast<uint64>(utcMilliseconds));
}

void PlaySkyControls::showWeather(uint64 gameplayTick)
{
    QString text = QStringLiteral("Weather tick %1").arg(gameplayTick);
    QString details;
    QFile file(mDirectory->filePath(QString::fromLatin1(WEATHER_FILE)));
    constexpr usize WEATHER_BYTES = WEATHER_WORDS * sizeof(uint64);
    if (file.open(QIODevice::ReadOnly) == true)
    {
        const QByteArray bytes = file.read(WEATHER_BYTES + 1);
        Record<WEATHER_WORDS> record;
        if (Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}, record) ==
            true)
        {
            StaticArray<float64, WEATHER_WORDS> values{};
            for (usize word = 1; word < WEATHER_WORDS; ++word)
            {
                values[word] = static_cast<float64>(static_cast<int64>(record[word])) / MILLIMETRES_PER_METRE;
            }
            constexpr usize CLOUD_X_WORD = 4;
            constexpr usize CLOUD_Z_WORD = 5;
            const foundation::math::Vector3d windWorld{values[1], values[2], values[3]};
            // The two files can be one frame apart, so the wind keeps its own tick in the details.
            text += QStringLiteral(" · wind %1 m/s").arg(foundation::math::Length(windWorld), 0, 'f', 1);
            details = QStringLiteral("At tick %1, wind at the player's eye: (%2, %3, %4) m/s. Clouds moved (%5, %6) m "
                                     "along World X and Z since Play started.")
                          .arg(record[0])
                          .arg(windWorld.X, 0, 'f', 2)
                          .arg(windWorld.Y, 0, 'f', 2)
                          .arg(windWorld.Z, 0, 'f', 2)
                          .arg(values[CLOUD_X_WORD], 0, 'f', 2)
                          .arg(values[CLOUD_Z_WORD], 0, 'f', 2);
        }
    }
    mWeatherTick->setText(text);
    mWeatherTick->setToolTip(details);
}

void PlaySkyControls::poll()
{
    QFile file(mDirectory->filePath(QString::fromLatin1(PRESENTED_FILE)));
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return;
    }
    constexpr usize STATUS_BYTES = PRESENTED_WORDS * sizeof(uint64);
    const QByteArray bytes = file.read(STATUS_BYTES + 1);
    Record<PRESENTED_WORDS> record;
    if (Decode({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}, record) == false)
    {
        return;
    }
    constexpr usize PAUSE_WORD = 3;
    constexpr usize GAMEPLAY_TICK_WORD = 4;
    showWeather(record[GAMEPLAY_TICK_WORD]);
    const QDateTime instant =
        QDateTime::fromMSecsSinceEpoch(J2000_UNIX_MILLISECONDS + static_cast<int64>(record[1]), GetUtcTimeZone());
    mAcknowledged = record[0];
    mPresentedDate = instant.date();
    mIsPaused = record[PAUSE_WORD] != 0;
    if (mHasFrame == false)
    {
        mMessage->clear();
        mHasFrame = true;
    }
    // Keep presenting while the field only holds focus, for example after Step or Reset, whose buttons do not take
    // focus on macOS. Stop only once the author types, which makes the text differ from the last presented time.
    if (mTime->hasFocus() == false || mTime->text() == mPresentedText)
    {
        const QSignalBlocker blocker(mTime);
        mTime->setDateTime(instant);
        mPresentedText = mTime->text();
    }
    if (mScrub->isSliderDown() == false)
    {
        const QSignalBlocker blocker(mScrub);
        mScrub->setValue(instant.time().msecsSinceStartOfDay() / MILLISECONDS_PER_SECOND);
    }
    mSpeed->setCurrentIndex(mSpeed->findData(static_cast<int>(record[2])));
    if (mHasQueuedScrub == true && mSent == mAcknowledged && mIsControllable == true)
    {
        mHasQueuedScrub = false;
        send(Command::Scrub, static_cast<uint64>(mQueuedScrub));
    }
    updateControls();
}
} // namespace ludus::editor
