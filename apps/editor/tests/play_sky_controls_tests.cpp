// The Play bar's sky controls against the launch-scoped exchange that a native player serves.

#include "../../first_person_player/player_sky_protocol.h"
#include "internal/play_sky_controls.h"
#include "internal/world_earth_time_zone.h"

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QString>
#include <QTest>
#include <QTime>
#include <QTimeZone>

#include <catch2/catch_test_macros.hpp>

using namespace ludus;
using namespace ludus::first_person::sky_control;

namespace
{
constexpr int WAIT_MILLISECONDS = 5000;
constexpr int SECONDS_AFTER_SCRUB = 10;
constexpr int HOUR_OF_NOON = 12;
constexpr int STEPPED_SECOND = 58;

foundation::uint64 ToJ2000(const QDateTime& instant)
{
    return static_cast<foundation::uint64>(instant.toMSecsSinceEpoch() - J2000_UNIX_MILLISECONDS);
}

QDateTime MakeUtc(int hour, int minute, int second)
{
    return QDateTime(QDate(2026, 6, 22), QTime(hour, minute, second), editor::GetUtcTimeZone());
}

/// Writes the record a paused player presents after acknowledging @p serial.
void PresentPaused(const QString& directory,
                   foundation::uint64 serial,
                   const QDateTime& instant,
                   foundation::uint64 tick)
{
    const Bytes<PRESENTED_WORDS> bytes =
        Encode(Record<PRESENTED_WORDS>{{serial, ToJ2000(instant), SPEED_PERCENT, 1, tick, 0, 0, 0, 0}});
    QSaveFile file(directory + QStringLiteral("/") + QString::fromLatin1(PRESENTED_FILE));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qint64>(bytes.GetSize())) ==
            static_cast<qint64>(bytes.GetSize()));
    REQUIRE(file.commit() == true);
}

bool ReadCommand(const QString& directory, Record<COMMAND_WORDS>& outCommand)
{
    QFile file(directory + QStringLiteral("/") + QString::fromLatin1(COMMAND_FILE));
    if (file.open(QIODevice::ReadOnly) == false)
    {
        return false;
    }
    const QByteArray bytes = file.readAll();
    return Decode<COMMAND_WORDS>(
        {reinterpret_cast<const foundation::uint8*>(bytes.constData()), static_cast<foundation::usize>(bytes.size())},
        outCommand);
}

QString FormatUtc(const QDateTime& instant)
{
    return instant.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss 'UTC'"));
}
} // namespace

TEST_CASE("Time of day keeps presenting the player's instant while it only holds focus", "[editor][play][play-sky]")
{
    editor::PlaySkyControls controls(nullptr);
    const QString directory = controls.Begin();
    REQUIRE(directory.isEmpty() == false);
    controls.SetControllable(true);
    QDateTimeEdit* timeOrNull = controls.findChild<QDateTimeEdit*>(QStringLiteral("playSkyTime"));
    QPushButton* stepOrNull = controls.findChild<QPushButton*>(QStringLiteral("playSkyStep"));
    REQUIRE(timeOrNull != nullptr);
    REQUIRE(stepOrNull != nullptr);

    const QDateTime paused = MakeUtc(0, 2, 7);
    PresentPaused(directory, 0, paused, 5);
    REQUIRE(QTest::qWaitFor([&]() { return timeOrNull->text() == FormatUtc(paused); }, WAIT_MILLISECONDS) == true);

    // An author clicks into the field and then presses Step. Step does not take focus on macOS, so the field keeps
    // it; the presented instant must still replace the old one.
    timeOrNull->setFocus();
    controls.activateWindow();
    REQUIRE(QTest::qWaitFor([&]() { return stepOrNull->isEnabled() == true; }, WAIT_MILLISECONDS) == true);
    stepOrNull->click();
    Record<COMMAND_WORDS> command{};
    REQUIRE(ReadCommand(directory, command) == true);
    CHECK(command[1] == static_cast<foundation::uint64>(Command::Step));
    const QDateTime stepped = MakeUtc(0, 2, STEPPED_SECOND);
    PresentPaused(directory, command[0], stepped, 6);
    CHECK(QTest::qWaitFor([&]() { return timeOrNull->text() == FormatUtc(stepped); }, WAIT_MILLISECONDS) == true);

    // Typing stops presentation so the poll cannot overwrite a time in progress.
    timeOrNull->setFocus();
    const QDateTime typed = MakeUtc(HOUR_OF_NOON, 0, 0);
    timeOrNull->setDateTime(typed);
    PresentPaused(directory, command[0], MakeUtc(0, 3, 0), 6);
    QTest::qWait(WAIT_MILLISECONDS / 25);
    CHECK(timeOrNull->text() == FormatUtc(typed));

    // Applying the edit sends the scrub; the acknowledged instant is presented again.
    Q_EMIT timeOrNull->editingFinished();
    REQUIRE(ReadCommand(directory, command) == true);
    CHECK(command[1] == static_cast<foundation::uint64>(Command::Scrub));
    CHECK(command[2] == ToJ2000(typed));
    PresentPaused(directory, command[0], typed, 6);
    const QDateTime later = typed.addSecs(SECONDS_AFTER_SCRUB);
    PresentPaused(directory, command[0], later, 6);
    CHECK(QTest::qWaitFor([&]() { return timeOrNull->text() == FormatUtc(later); }, WAIT_MILLISECONDS) == true);
    controls.End();
}

TEST_CASE("Play shows the wind at the player and the cloud movement with the weather tick", "[editor][play][play-sky]")
{
    editor::PlaySkyControls controls(nullptr);
    const QString directory = controls.Begin(false, true);
    REQUIRE(directory.isEmpty() == false);
    controls.SetControllable(true);
    QLabel* tickOrNull = controls.findChild<QLabel*>(QStringLiteral("playWeatherTick"));
    REQUIRE(tickOrNull != nullptr);
    const auto toWord = [](foundation::int64 millimetres) { return static_cast<foundation::uint64>(millimetres); };
    const Bytes<WEATHER_WORDS> bytes =
        Encode(Record<WEATHER_WORDS>{{7, toWord(-3000), toWord(0), toWord(4000), toWord(-12500), toWord(250)}});
    QSaveFile file(directory + QStringLiteral("/") + QString::fromLatin1(WEATHER_FILE));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(reinterpret_cast<const char*>(bytes.GetData()), static_cast<qint64>(bytes.GetSize())) ==
            static_cast<qint64>(bytes.GetSize()));
    REQUIRE(file.commit() == true);
    PresentPaused(directory, 0, MakeUtc(0, 0, 0), 7);
    REQUIRE(QTest::qWaitFor([&]() { return tickOrNull->text() == QStringLiteral("Weather tick 7 · wind 5.0 m/s"); },
                            WAIT_MILLISECONDS) == true);
    CHECK(tickOrNull->toolTip().contains(QStringLiteral("(-3.00, 0.00, 4.00) m/s")) == true);
    CHECK(tickOrNull->toolTip().contains(QStringLiteral("(-12.50, 0.25) m")) == true);
    controls.End();
}

TEST_CASE("A climate with fixed sky offers session controls without Earth edits", "[editor][play][play-sky]")
{
    editor::PlaySkyControls controls(nullptr);
    const QString directory = controls.Begin(false, true);
    REQUIRE(directory.isEmpty() == false);
    controls.SetControllable(true);
    QPushButton* stepOrNull = controls.findChild<QPushButton*>(QStringLiteral("playSkyStep"));
    QLabel* tickOrNull = controls.findChild<QLabel*>(QStringLiteral("playWeatherTick"));
    QDateTimeEdit* timeOrNull = controls.findChild<QDateTimeEdit*>(QStringLiteral("playSkyTime"));
    REQUIRE(stepOrNull != nullptr);
    REQUIRE(tickOrNull != nullptr);
    REQUIRE(timeOrNull != nullptr);
    PresentPaused(directory, 0, MakeUtc(0, 0, 0), 39);
    REQUIRE(QTest::qWaitFor([&]() { return stepOrNull->isEnabled() == true; }, WAIT_MILLISECONDS) == true);
    CHECK(timeOrNull->isVisible() == false);
    CHECK(stepOrNull->isVisible() == true);
    CHECK(tickOrNull->text() == QStringLiteral("Weather tick 39"));
    stepOrNull->click();
    Record<COMMAND_WORDS> command{};
    REQUIRE(ReadCommand(directory, command) == true);
    CHECK(command[1] == static_cast<foundation::uint64>(Command::Step));
    PresentPaused(directory, command[0], MakeUtc(0, 0, 0), 40);
    CHECK(QTest::qWaitFor([&]() { return tickOrNull->text() == QStringLiteral("Weather tick 40"); },
                          WAIT_MILLISECONDS) == true);
    controls.End();
}
