#pragma once

#include "../../../first_person_player/player_sky_protocol.h"

#include <ludus/foundation/base/types.h>

#include <QDate>
#include <QScopedPointer>
#include <QString>
#include <QTemporaryDir>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QDateTimeEdit;
class QLabel;
class QPushButton;
class QSlider;
class QTimer;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Owns the Editor side of one native Play session's sky controls and its private exchange directory.
class PlaySkyControls final : public QWidget
{
public:
    explicit PlaySkyControls(QWidget* parent);
    [[nodiscard]] QString Begin(bool hasSky = true, bool hasClimate = false);
    void End();
    void SetControllable(bool isControllable);

private:
    using Command = first_person::sky_control::Command;
    void poll();
    void showWeather(foundation::uint64 gameplayTick);
    void send(Command command, foundation::uint64 argument = 0);
    void scrub(foundation::int64 unixMilliseconds);
    void updateControls();

    QScopedPointer<QTemporaryDir> mDirectory;
    QTimer* mPoll;
    QLabel* mMessage;
    QWidget* mSkyFields;
    QLabel* mWeatherTick;
    QDateTimeEdit* mTime;
    QSlider* mScrub;
    QComboBox* mSpeed;
    QPushButton* mPause;
    QPushButton* mStep;
    QPushButton* mReset;
    foundation::uint64 mSent = 0;
    foundation::uint64 mAcknowledged = 0;
    foundation::int64 mQueuedScrub = 0;
    QString mPresentedText;
    QDate mPresentedDate;
    QDate mDragDate;
    bool mHasQueuedScrub = false;
    bool mHasFrame = false;
    bool mIsPaused = false;
    bool mHasTimeEdit = false;
    bool mIsControllable = false;
    bool mHasSessionControls = false;
    bool mHasReportedVisible = false;
};
} // namespace ludus::editor
